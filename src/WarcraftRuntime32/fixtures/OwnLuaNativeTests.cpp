#include "../OwnLua/LuaHost.h"
#include "../OwnLua/NativeCallX86.h"
#include "../OwnLua/NativeProvider.h"
#include "../OwnLua/NativeRegistry.h"
#include "../OwnLua/NativePoolLedger.h"

#include <windows.h>
#include <array>
#include <bit>
#include <iostream>
#include <limits>
#include <map>
#include <stdexcept>
#include <thread>

namespace {
using namespace Audastra::Runtime32;
using namespace Audastra::Runtime32::OwnLua;
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void Success(const LuaHostResult& result, const char* context) {
    if (!result.Succeeded()) throw std::runtime_error(std::string(context) + ": " + result.message);
}
std::uint32_t __cdecl FixtureMix(std::uint32_t a, std::uint32_t b, std::uint32_t c) {
    return a + 10 * b + 100 * c;
}
std::uint32_t __cdecl FixtureReal(const float* a, const float* b) { return std::bit_cast<std::uint32_t>(*a + *b); }
std::uint32_t __cdecl FixtureNone() { return 0x12345678; }
std::uint32_t __cdecl FixtureException() { RaiseException(0xe0420042, 0, 0, nullptr); return 0; }

struct HandleLife { bool alive = true; std::size_t references = 0; };
class FixtureOwner final : public NativeHandleOwner {
public:
    explicit FixtureOwner(std::shared_ptr<HandleLife> value) : life_(std::move(value)) { ++life_->references; }
    ~FixtureOwner() override { --life_->references; }
    bool Alive() const noexcept override { return life_->alive; }
private:
    std::shared_ptr<HandleLife> life_;
};
class FixturePoolOwner final : public NativeHandleOwner {
public:
    explicit FixturePoolOwner(std::shared_ptr<NativePoolLedger::Life> life):life_(std::move(life)){}
    bool Alive() const noexcept override{return life_->alive;}
private:
    std::shared_ptr<NativePoolLedger::Life> life_;
};
class FixtureOrdinalOwner final : public NativeHandleOwner {
public:
    explicit FixtureOrdinalOwner(std::shared_ptr<bool> vmAlive) : vmAlive_(std::move(vmAlive)) {}
    bool Alive() const noexcept override { return *vmAlive_; }
private:
    std::shared_ptr<bool> vmAlive_;
};

// 原创类型与生命周期提供者。cdecl fixture 只验证调用桥，不表示已接通 Game.dll VM。
class FixtureProvider final : public NativeProvider {
public:
    std::uint64_t generation = 7;
    std::size_t calls = 0;
    bool throwLookup = false;
    bool throwGlobalLookup = false;
    std::size_t globalReads = 0;
    bool expireOnGlobalRead = false;
    std::map<std::string, NativeGlobalDeclaration, std::less<>> globalDeclarations;
    std::map<std::string, NativeValue, std::less<>> globals;
    std::shared_ptr<HandleLife> timer = std::make_shared<HandleLife>();
    std::shared_ptr<HandleLife> unit = std::make_shared<HandleLife>();
    std::shared_ptr<bool> ordinalVmAlive = std::make_shared<bool>(true);
    std::size_t tagDestroys = 0;
    NativePoolLedger pool;
    const std::map<std::string, std::string, std::less<>> signatures{
        {"Integer", "(I)I"}, {"Real", "(RR)R"}, {"Boolean", "(B)B"}, {"String", "(S)S"},
        {"Handle", "()Hhandle;"}, {"Timer", "()Htimer;"}, {"Unit", "()Hunit;"},
        {"UseTimer", "(Htimer;)I"}, {"UseHandle", "(Hhandle;)I"},
        {"Callback", "(C)V"}, {"ReturnedCode", "()C"}, {"Void", "()V"},
        {"WrongResult", "()I"}, {"WrongHandle", "()Htimer;"}, {"StaleHandle", "()Htimer;"},
        {"BadReal", "()R"}, {"BadString", "()S"}, {"Throw", "(Htimer;)V"}, {"Fail", "()V"},
        {"Red", "()Hplayercolor;"}, {"ZeroRace", "()Hrace;"}, {"ColorValue", "(Hplayercolor;)I"},
        {"Pool", "()Hlightning;"},{"NewPool","()Hlightning;"},{"UsePool","(Hlightning;)I"},{"DestroyPool","(Hlightning;)V"},
        {"TagZero", "()Htexttag;"}, {"Tag", "()Htexttag;"}, {"UseTag", "(Htexttag;)I"}, {"DestroyTag", "(Htexttag;)V"},
        {"Weather", "()Hweathereffect;"}, {"UseWeather", "(Hweathereffect;)V"}
    };
    std::uint64_t Generation() const noexcept override { return generation; }
    std::optional<NativeSignature> Lookup(std::string_view name) const override {
        if (throwLookup) throw std::runtime_error("fixture lookup failure");
        const auto found = signatures.find(name);
        return found == signatures.end() ? std::optional<NativeSignature>{} : ParseNativeSignature(found->second);
    }
    std::optional<NativeGlobalDeclaration> LookupGlobal(std::string_view name) const override {
        if (throwGlobalLookup) throw std::runtime_error("fixture global lookup failure");
        const auto found = globalDeclarations.find(name);
        return found == globalDeclarations.end() ? std::nullopt : std::optional<NativeGlobalDeclaration>(found->second);
    }
    NativeCallResult ReadGlobal(std::string_view name) override {
        ++globalReads;
        if (expireOnGlobalRead) ++generation;
        const auto found = globals.find(name);
        return found == globals.end() ? NativeCallResult{false, {}, "fixture global absent"} : NativeCallResult{true, found->second, {}};
    }
    NativeCallResult WriteGlobal(std::string_view name, const NativeValue& value) override {
        const auto declaration = LookupGlobal(name);
        if (!declaration || declaration->constant || declaration->array) return {false, {}, "fixture declaration not writable"};
        globals[std::string(name)] = value; return {true, {}, {}};
    }
    std::optional<std::uint32_t> HandleMaximum() const override { return 64; }
    std::optional<NativeHandleDefinition> HandleDefinition(std::uint32_t id) const override {
        return id == 42 ? std::optional<NativeHandleDefinition>{{3, "tmr "}} : std::nullopt;
    }
    bool IsHandleType(std::string_view actual, std::string_view expected) const noexcept override {
        const bool known = actual == "timer" || actual == "unit" || actual == "handle" || actual == "playercolor" || actual == "race"
            || actual=="lightning" || actual=="texttag" || actual=="weathereffect";
        return known && (actual == expected || expected == "handle");
    }
    NativeHandle Handle(std::uint32_t value, std::string type, const std::shared_ptr<HandleLife>& life) {
        return {value, generation, std::move(type), std::make_shared<FixtureOwner>(life)};
    }
    NativeCallResult Invoke(std::string_view name, std::span<const NativeValue> args) override {
        ++calls;
        if (name == "Tag" || name == "TagZero")
            return {true, NativeHandle{name == "Tag" ? 7u : 0u, generation, "texttag",
                std::make_shared<FixtureOrdinalOwner>(ordinalVmAlive), NativeHandleKind::Ordinal}, {}};
        if (name == "UseTag") return {true, static_cast<std::int32_t>(std::get<NativeHandle>(args[0]).value), {}};
        if (name == "DestroyTag") { ++tagDestroys; return {true, {}, {}}; }
        if (name == "Weather")
            return {true, NativeHandle{0, generation, "weathereffect",
                std::make_shared<FixtureOrdinalOwner>(ordinalVmAlive), NativeHandleKind::Ordinal}, {}};
        if (name == "UseWeather") {
            const auto& weather = std::get<NativeHandle>(args[0]);
            Check(weather.value == 0 && weather.kind == NativeHandleKind::Ordinal && weather.type == "weathereffect",
                "zero-valued weather ordinal reaches provider unchanged");
            return {true, {}, {}};
        }
        if(name=="Pool" || name=="NewPool") {
            auto life=pool.Borrow(1);if(name=="NewPool" || !life)life=pool.Created(1);
            return {true,NativeHandle{1,generation,"lightning",std::make_shared<FixturePoolOwner>(std::move(life)),NativeHandleKind::Pool},{}};
        }
        if(name=="UsePool")return {true,static_cast<std::int32_t>(std::get<NativeHandle>(args[0]).value),{}};
        if(name=="DestroyPool"){pool.Destroyed(std::get<NativeHandle>(args[0]).value);return {true,{},{}};}
        if (name == "Integer" || name == "String" || name == "Boolean") return {true, args[0], {}};
        if (name == "Red" || name == "ZeroRace") {
            auto handle = Handle(0, name == "Red" ? "playercolor" : "race", unit);
            handle.kind = NativeHandleKind::Scalar;
            return {true, std::move(handle), {}};
        }
        if (name == "ColorValue") return {true, static_cast<std::int32_t>(std::get<NativeHandle>(args[0]).value), {}};
        if (name == "Real") {
            const auto a = std::get<float>(args[0]), b = std::get<float>(args[1]);
            const std::array words{reinterpret_cast<std::uint32_t>(&a), reinterpret_cast<std::uint32_t>(&b)};
            const auto called = InvokeNativeX86(reinterpret_cast<std::uintptr_t>(&FixtureReal), words);
            return {called.succeeded, std::bit_cast<float>(called.value), {}};
        }
        if (name == "Handle") return {true, Handle(42, "handle", timer), {}};
        if (name == "Timer") return {true, Handle(42, "timer", timer), {}};
        if (name == "Unit" || name == "WrongHandle") return {true, Handle(43, "unit", unit), {}};
        if (name == "StaleHandle") { auto value = Handle(44, "timer", timer); --value.generation; return {true, value, {}}; }
        if (name == "UseTimer" || name == "UseHandle") {
            return {true, static_cast<std::int32_t>(std::holds_alternative<std::monostate>(args[0]) ? 0 : std::get<NativeHandle>(args[0]).value), {}};
        }
        if (name == "Void") return {true, {}, {}};
        if (name == "WrongResult") return {true, std::string("not an integer"), {}};
        if (name == "BadReal") return {true, std::numeric_limits<float>::infinity(), {}};
        if (name == "BadString") return {true, std::string("a\0b", 3), {}};
        if (name == "Throw") throw std::runtime_error("fixture provider failure");
        if (name == "ReturnedCode") return {true, std::int32_t{1}, {}};
        return {false, {}, "fixture refused"};
    }
};

void NativeCalls() {
    const std::array<std::uint32_t, 3> words{1, 2, 3};
    const auto ordered = InvokeNativeX86(reinterpret_cast<std::uintptr_t>(&FixtureMix), words);
    Check(ordered.succeeded && ordered.value == 321, "cdecl argument order and EAX return");
    Check(InvokeNativeX86(reinterpret_cast<std::uintptr_t>(&FixtureNone), {}).value == 0x12345678, "zero args cdecl");
    const auto failed = InvokeNativeX86(reinterpret_cast<std::uintptr_t>(&FixtureException), {});
    Check(!failed.succeeded && failed.exception == 0xe0420042, "SEH exception produces explicit failed result");
    const std::array<std::uint32_t, 33> tooMany{};
    Check(!InvokeNativeX86(reinterpret_cast<std::uintptr_t>(&FixtureNone), tooMany).succeeded, "argument cap");
    Check(!InvokeNativeX86(0, {}).succeeded, "null function refused");

    NativeRegistry registry;
    Check(DescribeNativeRegistration(1167, "Outside", "()V", 17)
        == "acceptedEntries=1167; name=\"Outside\"; signature=\"()V\"; address=0x11",
        "scope diagnostics reuse the bounded native registration description");
    Check(registry.Observe("Mix", "(III)I", reinterpret_cast<std::uintptr_t>(&FixtureMix)), "registration");
    Check(registry.Observe("Mix", "(III)I", reinterpret_cast<std::uintptr_t>(&FixtureMix)), "identical registration");
    Check(registry.Size() == 1 && registry.Find("Mix") && !registry.Find("Missing"), "lookup");
    Check(registry.Observe("Mix", "(III)I;", reinterpret_cast<std::uintptr_t>(&FixtureMix)) && registry.Size() == 1,
        "actual scalar terminator normalizes to the same registered signature without skipping an entry");
    Check(!registry.Observe("Mix", "()I", reinterpret_cast<std::uintptr_t>(&FixtureNone)), "changed registration refused");
    Check(!registry.Valid() && !registry.Error().empty() && !registry.Find("Mix"), "registry failure latches");
    NativeRegistry invalid;
    Check(!invalid.Observe("Invalid", "(V)V", 1), "invalid signature refuses registry");
    Check(invalid.Error().find("gate=signature; acceptedEntries=0; name=\"Invalid\"; signature=\"(V)V\"; address=0x1") != std::string_view::npos,
        "registration refusal identifies the exact gate and bounded offending entry");
    const std::string firstFailure(invalid.Error());
    Check(!invalid.Observe("Later", "()V", 2) && invalid.Error() == firstFailure, "first refusal remains stable");
    NativeRegistry badName;
    Check(!badName.Observe(std::string(10000, '\n'), "()V", 1)
        && badName.Error().find("gate=name") != std::string_view::npos
        && badName.Error().find("\\x0a") != std::string_view::npos
        && badName.Error().find('\n') == std::string_view::npos && badName.Error().size() < 2048,
        "untrusted registration text is escaped and bounded in diagnostics");
    NativeRegistry badAddress;
    Check(!badAddress.Observe("Missing", "()V", 0) && badAddress.Error().find("gate=address") != std::string_view::npos,
        "registration refusal distinguishes the null function address");
}

void RegistrationPhases() {
    NativeRegistry registry;
    Check(registry.Collecting() && !registry.Ready() && !registry.Sealed(), "stock registration starts unready");
    Check(registry.Observe("Stock", "()I", 1) && registry.CompleteStock(), "complete stock batch");
    Check(!registry.Collecting() && registry.Ready(), "between batches does not permit arbitrary registration");
    Check(registry.BeginSupplement() && registry.Collecting() && !registry.Ready(), "supplement suspends readiness");
    Check(registry.Observe("Extra", "(S)V", 2) && registry.CompleteSupplement(), "complete explicit supplement batch");
    Check(registry.Size() == 2 && registry.Ready() && !registry.Collecting(), "both batches share one complete registry");
    Check(registry.Seal() && registry.Sealed() && registry.Ready() && !registry.Collecting(), "first Lua entry freezes registry");
    const NativeRegistry& providerView = registry;
    Check(providerView.Find("Stock") && providerView.Find("Extra") && registry.Seal(), "repeated module entry preserves frozen lookup");
    Check(!registry.Observe("Stock", "()I", 1) && !registry.Valid() && !providerView.Find("Stock")
        && registry.Error().find("gate=sealed") != std::string_view::npos,
        "even identical registration after Lua binding invalidates the shared provider snapshot");

    NativeRegistry between;
    Check(between.CompleteStock() && !between.Observe("Outside", "()V", 1)
        && between.Error().find("gate=registration-phase") != std::string_view::npos,
        "known signature outside an explicit batch still fails");
    NativeRegistry tooEarly;
    Check(!tooEarly.BeginSupplement() && !tooEarly.Valid(), "supplement requires completed stock batch");
    NativeRegistry partialStock;
    Check(!partialStock.Seal() && !partialStock.Valid(), "Lua cannot bind during stock registration");
    NativeRegistry partialSupplement;
    Check(partialSupplement.CompleteStock() && partialSupplement.BeginSupplement()
        && !partialSupplement.Seal() && !partialSupplement.Valid(), "Lua cannot bind a partial supplement");
    NativeRegistry nested;
    Check(nested.CompleteStock() && nested.BeginSupplement() && !nested.BeginSupplement() && !nested.Valid(),
        "nested supplement fails rather than reusing the collecting batch");
    // 1.27a 从主菜单进局域网时，补充批次会在没有新 stock 批次的情况下再来一遍。
    NativeRegistry repeated;
    Check(repeated.CompleteStock() && repeated.BeginSupplement() && repeated.Observe("Extra", "(S)V", 2) && repeated.CompleteSupplement()
        && repeated.BeginSupplement() && repeated.Collecting() && !repeated.Ready(), "the supplement can come again before Lua is bound");
    Check(repeated.Observe("Extra", "(S)V", 2) && repeated.CompleteSupplement() && repeated.Ready() && repeated.Size() == 1 && repeated.Seal(),
        "an identical repeat leaves the registry as it was");
    Check(!repeated.BeginSupplement() && !repeated.Valid(), "nothing is registered again once Lua is bound");
    NativeRegistry differs;
    Check(differs.CompleteStock() && differs.BeginSupplement() && differs.Observe("Extra", "(S)V", 2) && differs.CompleteSupplement()
        && differs.BeginSupplement() && !differs.Observe("Extra", "(S)V", 3) && !differs.Valid()
        && differs.Error().find("gate=changed-registration") != std::string_view::npos, "a repeat with another function fails");
    NativeRegistry bound;
    Check(bound.CompleteStock() && bound.Seal() && !bound.BeginSupplement() && !bound.Valid(),
        "stock-only Lua binding also forbids later supplemental mutation");
    NativeRegistry corrupt;
    Check(corrupt.CompleteStock() && corrupt.BeginSupplement() && !corrupt.Observe("Bad", "(?)V", 1),
        "bad supplemental entry latches its original refusal");
    const std::string firstFailure(corrupt.Error());
    Check(!corrupt.CompleteSupplement() && !corrupt.Ready() && corrupt.Error() == firstFailure,
        "ending a failed batch cannot restore readiness or overwrite the first error");
}

void ConversionAndLifetimes() {
    const auto provider = std::make_shared<FixtureProvider>();
    {
        LuaHost host({});
        Check(!host.BindNatives(provider).Succeeded(), "bind before initialization refused");
        Success(host.Initialize(), "initialize");
        Success(host.BindNatives(provider), "bind original provider");
        Check(!host.BindNatives(provider).Succeeded(), "duplicate provider refused");
        Success(host.Execute("j=require('jass.common'); assert(j.Integer(-2147483648)==-2147483648); assert(j.Integer(2147483647)==2147483647); assert(j.Integer(2.0)==2); assert(j.Real(1.25,2.5)==3.75); assert(j.Boolean(false)==false); assert(j.String('中文')=='中文'); assert(j.String(nil)==nil); assert(select('#',j.Void())==0)", "@types.lua"), "primitive conversion");
        for (const auto source : {"j.Integer(2147483648)", "j.Integer(-2147483649)", "j.Integer(1.5)", "j.Integer('1')",
            "j.Boolean(1)", "j.Real(0/0,1)", "j.Real(math.huge,1)", "j.Real(1e40,1)", "j.Real('1',1)",
            "j.String(1)", "j.String('a'..string.char(0)..'b')", "j.String(string.char(255))", "j.Integer()", "j.Integer(1,2)",
            "j.Callback(function() return true end)", "j.UseTimer(42)", "j.Unknown()"}) {
            const auto before = provider->calls;
            const auto result = host.Execute(source, "@invalid.lua");
            Check(result.code == LuaReloadResult::RuntimeError && result.message.find("invalid.lua") != std::string::npos,
                "invalid argument has source location");
            Check(provider->calls == before, "invalid argument does not call native");
        }
        Success(host.Execute("generic=j.Handle(); keys={[generic]='present'}; timer=j.Timer(); assert(rawequal(generic,timer)); assert(keys[timer]=='present'); assert(j.UseTimer(generic)==42); assert(j.UseHandle(timer)==42); assert(j.UseTimer(nil)==0); unit=j.Unit(); assert(j.UseHandle(unit)==43); assert(not rawequal(unit,timer)); assert(getmetatable(timer)=='native handle')", "@handles.lua"), "typed handle identity and upgrade");
        Check(provider->timer->references == 1 && provider->unit->references == 1, "canonical userdata owns only one reference");
        const auto beforeWrong = provider->calls;
        Check(host.Execute("j.UseTimer(unit)", "@wrong-type.lua").code == LuaReloadResult::RuntimeError, "unrelated handle rejected");
        Check(provider->calls == beforeWrong, "wrong handle does not reach provider");
        for (const auto source : {"j.WrongResult()", "j.WrongHandle()", "j.StaleHandle()", "j.BadReal()", "j.BadString()", "j.ReturnedCode()", "j.Fail()", "j.Throw(timer)"}) {
            Check(host.Execute(source, "@provider.lua").code == LuaReloadResult::RuntimeError, "bad provider result refused");
        }
        Check(provider->timer->references == 1, "C++ unwinding releases temporary handle arguments on error");
        provider->throwLookup = true;
        Check(host.Execute("j.Integer(1)", "@lookup.lua").message.find("fixture lookup failure") != std::string::npos, "lookup exception reported");
        provider->throwLookup = false;
        provider->timer->alive = false;
        const auto beforeDead = provider->calls;
        Check(host.Execute("j.UseTimer(timer)", "@dead.lua").code == LuaReloadResult::RuntimeError && provider->calls == beforeDead, "destroyed handle refused");
        const auto previous = provider->timer;
        provider->timer = std::make_shared<HandleLife>();
        Success(host.Execute("replacement=j.Timer(); assert(not rawequal(timer,replacement)); assert(keys[replacement]==nil); assert(j.UseTimer(replacement)==42)", "@reuse.lua"), "reused handle ID does not revive stale Lua identity");
        Check(previous->references == 1 && provider->timer->references == 1, "both retained identities release independently");
        Success(host.Execute("red=j.Red(); racezero=j.ZeroRace(); assert(red~=nil and j.ColorValue(red)==0); assert(rawequal(red,j.Red())); assert(red~=racezero); assert(not rawequal(red,racezero)); enumkeys={[red]='red',[racezero]='race'}; assert(enumkeys[j.Red()]=='red')", "@scalar-handles.lua"), "zero-valued native enums preserve type and Lua table identity");
        Check(!host.Execute("j.ColorValue(racezero)", "@wrong-enum.lua").Succeeded(), "different zero-valued native enum types do not interchange");
        Success(host.Execute("cached=j.Integer", "@cache.lua"), "cache native closure");
        ++provider->generation;
        const auto beforeStale = provider->calls;
        Check(host.Execute("cached(1)", "@generation.lua").code == LuaReloadResult::RuntimeError && provider->calls == beforeStale, "cached closure refuses expired generation");
    }
    Check(provider->timer->references == 0 && provider->unit->references == 0, "lua_close releases native handle owners");
    LuaHost wrongThread({}); Success(wrongThread.Initialize(), "thread initialize");
    bool refused = false;
    std::thread worker([&] { refused = !wrongThread.BindNatives(provider).Succeeded(); }); worker.join();
    Check(refused, "only initialize thread may bind provider");
}
void GlobalReads() {
    auto provider = std::make_shared<FixtureProvider>();
    provider->globalDeclarations = {
        {"Integer", {{NativeKind::Integer, {}}, false, true}},
        {"FixtureFlag", {{NativeKind::Boolean, {}}, false, false}},
        {"FixtureText", {{NativeKind::String, {}}, false, false}},
        {"FixtureReal", {{NativeKind::Real, {}}, false, false}},
        {"FixtureTimer", {{NativeKind::Handle, "timer"}, false, false}},
        {"FixtureArray", {{NativeKind::Integer, {}}, true, false}},
        {"FixtureCode", {{NativeKind::Code, {}}, false, false}},
        {"FixtureBad", {{NativeKind::Integer, {}}, false, false}},
        {"FixtureAbsent", {{NativeKind::String, {}}, false, false}}
    };
    provider->globals = {{"Integer", std::int32_t{17}}, {"FixtureFlag", false}, {"FixtureText", std::monostate{}},
        {"FixtureReal", 1.5f}, {"FixtureTimer", provider->Handle(42, "timer", provider->timer)},
        {"FixtureBad", std::string("wrong type")}};
    LuaHost host({}); Success(host.Initialize(), "global host initialize");
    Success(host.Execute("savedRawset=rawset; local t={}; assert(rawequal(rawset(t,'name',7),t) and t.name==7)", "@rawset-before-bind.lua"),
        "normal user rawset remains available before native binding");
    Success(host.BindNatives(provider), "global provider");
    Success(host.Execute("j=require('jass.common'); g=require('jass.globals'); assert(j.Integer(3)==3); assert(g.Integer==17); assert(j.FixtureFlag==false and g.FixtureFlag==false); assert(j.FixtureText==nil and g.FixtureText==nil); assert(j.FixtureReal==1.5); assert(rawequal(g.FixtureTimer,j.Timer()))", "@globals.lua"),
        "native priority, globals-only view, primitive null and shared handle identity");
    provider->globals["FixtureFlag"] = true;
    Success(host.Execute("assert(j.FixtureFlag==true and g.FixtureFlag==true)", "@current-global.lua"), "global values are read each time, not cached");
    const auto before = provider->globalReads;
    for (const auto source : {"return g.FixtureArray", "return g.FixtureCode", "return g.Unknown", "j.FixtureFlag=false", "g.Integer=5",
            "rawset(g,'Integer',5)", "rawset(j,'Integer',5)", "savedRawset(g,'Integer',5)", "savedRawset(j,'Integer',5)"})
        Check(!host.Execute(source, "@global-rejected.lua").Succeeded(), "unsupported reads and all writes explicitly refused");
    Check(before == provider->globalReads && std::get<bool>(provider->globals["FixtureFlag"])
        && std::get<std::int32_t>(provider->globals["Integer"]) == 17, "rejected access never calls provider or shadows a global");
    Success(host.Execute("g.FixtureFlag=false; g.FixtureText='changed'; g.FixtureReal=0.125; g.FixtureTimer=nil; "
        "assert(g.FixtureFlag==false and g.FixtureText=='changed' and g.FixtureReal==0.125 and g.FixtureTimer==nil)", "@global-write.lua"), "typed writes reach provider without shadow fields");
    for (const auto source : {"g.FixtureFlag=1", "g.FixtureReal='bad'", "g.FixtureTimer=42", "g.Integer=9", "g.FixtureArray=1", "g.Unknown=1"})
        Check(!host.Execute(source, "@global-write-rejected.lua").Succeeded(), "invalid and constant writes rejected");
    Success(host.Execute("local d=require('jass.debug'); assert(d.handlemax()==64); local v=d.handledef(42); "
        "assert(v.reference==3 and v.type=='tmr ' and d.handledef(1)==nil)", "@handle-definition.lua"), "actual provider handle diagnostics");
    for (const auto source : {"return g.FixtureBad", "return g.FixtureAbsent"})
        Check(!host.Execute(source, "@global-provider.lua").Succeeded(), "bad global provider value refused");
    provider->throwGlobalLookup = true;
    Check(host.Execute("return g.Integer", "@global-throw.lua").message.find("fixture global lookup failure") != std::string::npos,
        "global lookup exception reaches source diagnostic");
    provider->throwGlobalLookup = false;
    provider->expireOnGlobalRead = true;
    Check(!host.Execute("return g.Integer", "@global-expire-during-read.lua").Succeeded(),
        "primitive global cannot escape a provider that expires while reading");
    provider->expireOnGlobalRead = false;
    ++provider->generation;
    const auto expiredReads = provider->globalReads;
    Check(!host.Execute("return g.Integer", "@global-expired.lua").Succeeded()
        && !host.Execute("return j.FixtureFlag", "@global-expired.lua").Succeeded()
        && expiredReads == provider->globalReads, "expired globals never reach the provider");
}
}

void PoolLifetimes() {
    NativePoolLedger ledger;
    Check(!ledger.Created(0) && !ledger.Borrow(7),"zero/foreign pool id is not borrowed");
    auto old=ledger.Created(1);Check(old && ledger.Borrow(1)==old,"created pool state shared by aliases");
    auto replacement=ledger.Created(1);Check(!old->alive && replacement->alive,"same number never revives previous life");
    ledger.Destroyed(1);Check(!replacement->alive && !ledger.Borrow(1),"explicit destroy invalidates every alias");
    for(std::uint32_t i=1;i<=NativePoolLedger::kMaximumLive;++i)Check(ledger.Created(i)!=nullptr,"bounded live pool allocation");
    Check(!ledger.CanCreate() && !ledger.Created(5000),"pool tracking budget enforced");
    old=ledger.Borrow(1);ledger.Clear();Check(!old->alive && ledger.CanCreate(),"VM detach invalidates before number reuse");
    auto provider=std::make_shared<FixtureProvider>();LuaHost host({});Success(host.Initialize(),"pool fixture host");
    Success(host.BindNatives(provider),"pool fixture provider");
    Success(host.Execute("j=require('jass.common'); p=j.Pool(); assert(rawequal(p,j.Pool()) and j.UsePool(p)==1); j.DestroyPool(p)","@pool.lua"),"pool aliases and explicit destroy");
    auto calls=provider->calls;
    Check(!host.Execute("j.UsePool(p)","@pool-stale.lua").Succeeded() && provider->calls==calls,"stale pool rejected before provider");
    Success(host.Execute("q=j.NewPool(); assert(not rawequal(p,q) and p~=q and j.UsePool(q)==1)","@pool-reuse.lua"),"pool number reuse creates distinct userdata");
    calls=provider->calls;++provider->generation;
    Check(!host.Execute("j.UsePool(q)","@pool-epoch.lua").Succeeded() && provider->calls==calls,"old VM pool rejected before provider");
}
void OrdinalSemantics() {
    auto provider = std::make_shared<FixtureProvider>();
    provider->globalDeclarations = {
        {"RawTag", {{NativeKind::Handle, "texttag"}, false, false}},
        {"RawWeather", {{NativeKind::Handle, "weathereffect"}, false, false}}
    };
    provider->globals = {{"RawTag", std::int32_t{0}}, {"RawWeather", std::int32_t{0}}};
    {
        LuaHost host({}); Success(host.Initialize(), "ordinal host initialize");
        Success(host.BindNatives(provider), "ordinal provider");
        Success(host.Execute("j=require('jass.common'); g=require('jass.globals'); "
            "z=j.TagZero(); t=j.Tag(); assert(type(z)=='userdata' and z~=nil and j.UseTag(z)==0); "
            "assert(j.UseTag(t)==7 and rawequal(z,j.TagZero())); "
            "j.DestroyTag(z); assert(j.UseTag(z)==0 and rawequal(z,j.TagZero())); "
            "j.DestroyTag(t); reused=j.Tag(); assert(rawequal(t,reused) and j.UseTag(t)==7)",
            "@ordinal-native.lua"), "native zero and stale ordinal retain JASS value semantics");
        Check(provider->tagDestroys == 2 && provider->timer->references == 0 && provider->unit->references == 0,
            "ordinal does not use reference owners or native object lifetime ledger");
        Success(host.Execute("unrelated=j.Timer()", "@ordinal-other-type.lua"), "prepare unrelated handle");
        for (const auto source : {"j.UseTag(0)", "j.UseTag(7)", "j.UseTag(nil)", "j.UseTag(unrelated)",
                "g.RawTag=nil", "g.RawTag=0"}) {
            const auto calls = provider->calls;
            const auto result = host.Execute(source, "@ordinal-forgery.lua");
            Check(!result.Succeeded() && result.message.find("ordinal-forgery.lua") != std::string::npos,
                "ordinal forgery and unrelated type report source position");
            Check(provider->calls == calls, "invalid ordinal never invokes provider");
        }
        const auto reads = provider->globalReads;
        for (const auto source : {"return g.RawTag", "return j.RawTag", "return g.RawWeather"})
            Check(!host.Execute(source, "@ordinal-global.lua").Succeeded(), "raw globals cannot mint ordinal values");
        Check(provider->globalReads == reads, "raw ordinal global rejected before provider read");
        Success(host.Execute("weather=j.Weather(); assert(type(weather)=='userdata' and not rawequal(z,weather)); "
            "assert(rawequal(weather,j.Weather())); j.UseWeather(weather)", "@weather-native.lua"),
            "native-produced weather ordinal zero roundtrips with a distinct Lua type");
        for (const auto source : {"j.UseWeather(0)", "j.UseWeather(nil)", "j.UseWeather(z)", "j.UseWeather(unrelated)"}) {
            const auto calls = provider->calls;
            const auto result = host.Execute(source, "@weather-refused.lua");
            Check(!result.Succeeded() && result.message.find("weathereffect") != std::string::npos
                && provider->calls == calls, "weather consumer rejects forged and unrelated values before provider");
        }
        const auto destroyed = provider->tagDestroys;
        Success(host.Execute("z=nil; t=nil; reused=nil; collectgarbage('collect')", "@ordinal-gc.lua"), "ordinal GC");
        Check(provider->tagDestroys == destroyed, "Lua GC does not destroy native ordinal objects");
        Success(host.Execute("old=j.TagZero()", "@ordinal-old.lua"), "ordinal before VM change");
        const auto calls = provider->calls; ++provider->generation;
        Check(!host.Execute("j.UseTag(old)", "@ordinal-epoch.lua").Succeeded() && provider->calls == calls,
            "old VM ordinal refused before native");
        Check(!host.Execute("j.UseWeather(weather)", "@weather-epoch.lua").Succeeded() && provider->calls == calls,
            "old VM weather ordinal refused before native");
    }
    Check(provider->tagDestroys == 2 && provider->timer->references == 0 && provider->unit->references == 0,
        "lua_close does not call native destroy or retain ordinal game references");
}
int main() {
    try {
        NativeCalls(); RegistrationPhases(); ConversionAndLifetimes(); GlobalReads(); PoolLifetimes(); OrdinalSemantics();
        std::cout << "Own Lua native conversions passed; original cdecl/handle fixture only; game_evidence=0\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
