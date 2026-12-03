#include <QTest>

#include "transport/joy_crypto.h"

// 签名与 JWT 的已知向量，全部按 joyinside/crypto.py 的算法在本机用 Python 复算：
// 四键拼串 = accesskeyid=AKID123&accessnonce=0123...&accesstimestamp=1700000000000&accessversion=V2
// 五键 = 上面再加 &botid=BOT42；HMAC-MD5 的密钥是 S3CRET。
// JWT 用 did=010203040506、timestamp=1700000000、密钥 TOKEN-SECRET 复算。

class TestJoyCrypto : public QObject
{
    Q_OBJECT

private slots:
    void signsFourKeys();
    void signsFiveKeys();
    void returnsEmptyWithoutSecret();
    void computesMd5Hex();
    void buildsJwtVector();
    void returnsEmptyJwtWithoutToken();
};

// 四键签名：getToken 用的那种，不带 botId。
void TestJoyCrypto::signsFourKeys()
{
    const QString signature = transport::joyinsideSign(
        QStringLiteral("AKID123"), QStringLiteral("S3CRET"), QStringLiteral("1700000000000"),
        QStringLiteral("0123456789abcdef0123456789abcdef"), QString());
    QCOMPARE(signature, QStringLiteral("0ace6576b6fd3f9834b9e73aac9f4117"));
}

// 五键签名：WSS 鉴权用，多一个 botId。
void TestJoyCrypto::signsFiveKeys()
{
    const QString signature = transport::joyinsideSign(
        QStringLiteral("AKID123"), QStringLiteral("S3CRET"), QStringLiteral("1700000000000"),
        QStringLiteral("0123456789abcdef0123456789abcdef"), QStringLiteral("BOT42"));
    QCOMPARE(signature, QStringLiteral("84b5bb020a4c6c30e4e212d93a7eb97d"));
}

// 凭据缺失时不签名，返回空串，调用方据此报「未填」。
void TestJoyCrypto::returnsEmptyWithoutSecret()
{
    QVERIFY(transport::joyinsideSign(QString(), QStringLiteral("S3CRET"),
                                     QStringLiteral("1700000000000"), QString(), QString()).isEmpty());
}

// deviceId 的后半段是 md5(sn)，这里钉住已知值。
void TestJoyCrypto::computesMd5Hex()
{
    QCOMPARE(transport::md5Hex(QByteArrayLiteral("010203040506")),
             QStringLiteral("2f22af9cb71469c8cd7ade2d5f9d69db"));
}

// JWT 三段式：header 固定、payload 里 did 与 timestamp、签名用 HS256，整体无 = 填充。
void TestJoyCrypto::buildsJwtVector()
{
    const QString jwt = transport::jwtHs256(QStringLiteral("010203040506"),
                                            QStringLiteral("TOKEN-SECRET"), 1700000000);
    QCOMPARE(jwt,
             QStringLiteral("eyJ0eXAiOiJKV1QiLCJhbGciOiJIUzI1NiJ9."
                            "eyJkaWQiOiIwMTAyMDMwNDA1MDYiLCJ0aW1lc3RhbXAiOiAxNzAwMDAwMDAwfQ."
                            "6sAWTsuWs0PuqcU7a_dDWgsA1hjEZP_oi2ij64t4RXc"));
    QCOMPARE(jwt.count(QLatin1Char('.')), 2);
    QVERIFY(!jwt.contains(QLatin1Char('=')));
}

// 没有 deviceToken 时不生成 JWT，调用方走 audio-only。
void TestJoyCrypto::returnsEmptyJwtWithoutToken()
{
    QVERIFY(transport::jwtHs256(QStringLiteral("010203040506"), QString(), 1700000000).isEmpty());
}

QTEST_GUILESS_MAIN(TestJoyCrypto)
#include "test_joy_crypto.moc"
