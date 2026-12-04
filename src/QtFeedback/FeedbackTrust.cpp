#include "FeedbackClient.h"

namespace War3Map::QtFeedback {
namespace {

// 错误报告服务器用 IP 和非 80/443 端口、不走公共证书；服务器证书由这张自建 CA 签发（到 2046 年）。
// 这里只有公开的 CA 证书，CA 私钥不在仓库里。
constexpr char kFeedbackCaPem[] = R"(-----BEGIN CERTIFICATE-----
MIIBpjCCAUygAwIBAgIUWpiZwY0NjYcOMY9lS/5wx4QHF20wCgYIKoZIzj0EAwIw
HzEdMBsGA1UEAwwUQXVkYXN0cmEgRmVlZGJhY2sgQ0EwHhcNMjYxMjA0MDU1MTQy
WhcNNDYxMTI5MDU1MTQyWjAfMR0wGwYDVQQDDBRBdWRhc3RyYSBGZWVkYmFjayBD
QTBZMBMGByqGSM49AgEGCCqGSM49AwEHA0IABJEqK+pu16wYN6MyBDjqfD/pTbkt
hO9SAqjUBTKhgZWlvstixi9QnU620i5fT3sowa9Yxcn+GTywm+aO8PtwR2ujZjBk
MB0GA1UdDgQWBBQ6j6eeZrWA9KXa+47VpUlmUsNXuzAfBgNVHSMEGDAWgBQ6j6ee
ZrWA9KXa+47VpUlmUsNXuzASBgNVHRMBAf8ECDAGAQH/AgEAMA4GA1UdDwEB/wQE
AwIBBjAKBggqhkjOPQQDAgNIADBFAiBo/Bqi1+Fvk87WaqLax0bFATbI+oXqmH4k
dYlxcoYHggIhALIXShttwpJDjPcBPalyL3pNjnuvE/mLNCmfHcHlorNY
-----END CERTIFICATE-----
)";

} // namespace

QList<QSslCertificate> FeedbackCaCertificates() {
    return QSslCertificate::fromData(QByteArray(kFeedbackCaPem), QSsl::Pem);
}

QList<QSslCertificate> PublishedFeedbackTrust() {
    return PublishedFeedbackEndpoint().isEmpty() ? QList<QSslCertificate>{} : FeedbackCaCertificates();
}

} // namespace War3Map::QtFeedback
