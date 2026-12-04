// CloudPage 的第 4 个翻译单元：有声书下发事件、章节下载、1 秒保活与停止（FB-433..438）。

#include "pages/cloud/CloudPage.h"

#include <QDir>
#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>

namespace
{
// 等前导 TTS 播完最多 150 拍（15 秒，cloud_page.py:1384）。
constexpr int kBookWaitStartTicks = 150;
// 书被 TTS 顶替后最多等 600 拍（60 秒，cloud_page.py:1406）。
constexpr int kBookWaitBargeTicks = 600;
// 章节音频下载超时 30 秒（cloud_page.py:1373）。
constexpr int kBookDownloadTimeoutMs = 30000;const char kBookTempName[] = "joyinside_book_tmp.mp3";
}

namespace pages
{
// 有声书下发事件：PLAY 记参数并按 includeTTS 决定是否立刻开始，STOP 停止（FB-433）。
void CloudPage::handleBookEvent(const QString &eventType, const QJsonObject &eventData)
{
    // 业务条件：下发播书，先落参数再决定什么时候开始下载。
    if (eventType == QLatin1String("AUDIO_BOOK_PLAY"))
    {
        m_book.bookId = eventData.value(QStringLiteral("bookId")).toString();
        m_book.chapterId = eventData.value(QStringLiteral("chapterId")).toString();
        m_book.url = eventData.value(QStringLiteral("audioURL")).toString();
        m_book.includeTts = eventData.value(QStringLiteral("includeTTS")).toBool(true);
        m_book.started = false;
        appendChatLine(QStringLiteral("云端下发播书: book=%1 chapter=%2 includeTTS=%3")
                           .arg(m_book.bookId, m_book.chapterId,
                                m_book.includeTts ? QStringLiteral("True") : QStringLiteral("False")));
        // 业务条件：没有前导 TTS，直接开始下载播放。
        if (!m_book.includeTts)
        {
            startBook();
        }
        return;
    }
    // 业务条件：下发停止播书。
    if (eventType == QLatin1String("AUDIO_BOOK_STOP"))
    {
        appendChatLine(QStringLiteral("云端下发停止播书"));
        stopBook();
        return;
    }
    // AUDIO_BOOK_PANG 是服务端保活回执，源码直接忽略。
}

// 开始播书：上行 AUDIO_BOOK_PLAY 并起章节下载（FB-434）。
void CloudPage::startBook()
{
    // 业务条件：没有音频地址或已经启动过，不重复上行。
    if (m_book.url.isEmpty() || m_book.started)
    {
        return;
    }
    m_book.started = true;
    appendChatLine(QStringLiteral("开始播书: 上行 AUDIO_BOOK_PLAY, 下载章节音频 ..."));
    m_client->bookPlay(m_book.bookId, m_book.chapterId);
    startBookDownload();
}

// 拉章节音频到临时文件（FB-435）：超时 30 秒，边收边写。
void CloudPage::startBookDownload()
{
    m_bookTempPath = QDir::tempPath() + QLatin1Char('/') + QLatin1String(kBookTempName);
    m_bookFile = new QFile(m_bookTempPath, this);
    // 业务条件：临时文件打不开，按播书失败收尾。
    if (!m_bookFile->open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        appendFrameLine(QStringLiteral("E"), QStringLiteral("播书失败: 写不了临时文件"));
        clearBook();
        return;
    }
    QNetworkRequest request{QUrl(m_book.url)};
    request.setTransferTimeout(kBookDownloadTimeoutMs);
    m_bookReply = m_network->get(request);
    connect(m_bookReply, &QNetworkReply::readyRead, this, [this]()
    {
        // 业务条件：文件还开着就把新收到的字节写进去。
        if (m_bookFile != nullptr)
        {
            m_bookFile->write(m_bookReply->readAll());
        }
    });
    connect(m_bookReply, &QNetworkReply::finished, this, &CloudPage::onBookDownloadFinished);
}

// 章节下载结束：失败记「播书失败」，成功就等本机播放空闲（FB-435）。
void CloudPage::onBookDownloadFinished()
{
    // 先把成员摘下来再处理：abort() 会同步再发一次 finished，不摘指针就会重入。
    QNetworkReply *reply = m_bookReply;
    QFile *file = m_bookFile;
    m_bookReply = nullptr;
    m_bookFile = nullptr;
    if (reply != nullptr)
    {
        reply->disconnect(this);
    }
    if (file != nullptr)
    {
        file->close();
        file->deleteLater();
    }
    QString error;
    // 业务条件：回复对象还在且出错，取原因文本。
    if (reply != nullptr && reply->error() != QNetworkReply::NoError)
    {
        error = reply->errorString();
    }
    if (reply != nullptr)
    {
        reply->deleteLater();
    }
    // 业务条件：下载失败，按源码往原始帧写「播书失败: <原因>」并放弃这一本。
    if (!error.isEmpty())
    {
        appendFrameLine(QStringLiteral("E"), QStringLiteral("播书失败: %1").arg(error));
        clearBook();
        return;
    }
    // 业务条件：播放通道不可用，按 Python「pygame 不可用」的口径记一条并放弃。
    if (!m_player->available())
    {
        appendChatLine(QStringLiteral("TTS 播放不可用, 无法播放有声书"));
        clearBook();
        return;
    }
    waitForTtsIdle(BookWaitPurpose::BeforeStart);
}

// 等本机播放空闲：100 毫秒一拍，直到空闲或到上限（cloud_page.py:1384-1389、1406-1409）。
void CloudPage::waitForTtsIdle(BookWaitPurpose purpose)
{
    m_bookWaitPurpose = purpose;
    m_bookWaitTicks = 0;
    m_bookWaitTimer->start();
}

// 等空闲的轮询回调：空闲后按用途开播或从头重放（FB-435、FB-437）。
void CloudPage::bookWaitTick()
{
    m_bookWaitTicks += 1;
    const int limit = (m_bookWaitPurpose == BookWaitPurpose::BeforeStart) ? kBookWaitStartTicks
                                                                         : kBookWaitBargeTicks;
    // 业务条件：本机还在放声音且没等够上限，继续等下一拍。
    if (m_player->busy() && m_bookWaitTicks < limit)
    {
        return;
    }
    m_bookWaitTimer->stop();
    // 业务条件：等的是「开始放书」，直接开播。
    if (m_bookWaitPurpose == BookWaitPurpose::BeforeStart)
    {
        beginBookPlayback();
        return;
    }
    // 业务条件：等的是「被 TTS 顶替后重放」，书还在就从头重放并继续保活。
    if (!m_bookTempPath.isEmpty() && m_player->playBook(m_bookTempPath))
    {
        m_bookPingTimer->start();
    }
}

// 真正开始放书：开播并起 1 秒保活（FB-435）。
void CloudPage::beginBookPlayback()
{
    // 业务条件：播不了（文件坏、没有播放设备），记一条并放弃这一本。
    if (!m_player->playBook(m_bookTempPath))
    {
        appendChatLine(QStringLiteral("TTS 播放不可用, 无法播放有声书"));
        clearBook();
        return;
    }
    appendChatLine(QStringLiteral("🎵 有声书开始播放"));
    m_bookPingTimer->start();
}

// 播书保活：每秒上行一次 PING，并判断书是播完还是被 TTS 顶替（FB-436、FB-437）。
void CloudPage::bookPingTick()
{
    m_client->bookPing();
    // 业务条件：书还在播，只发保活。
    if (m_player->bookPlaying())
    {
        return;
    }
    // 业务条件：本轮 TTS 播过（用户插话触发的 barge-in），书是被顶替的，不算播完。
    if (m_player->ttsWasPlaying())
    {
        m_player->resetTtsFlag();
        waitForTtsIdle(BookWaitPurpose::AfterBargeIn);
        return;
    }
    finishBookNaturally();
}

// 自然播完：补发 finish=true 的 STOP 并清状态（FB-436）。
void CloudPage::finishBookNaturally()
{
    m_bookPingTimer->stop();
    m_bookWaitTimer->stop();
    // 业务条件：还连着且当前这本书没被换掉，才补发播完上报。
    if (m_client->isConnected() && !m_book.bookId.isEmpty())
    {
        m_client->bookStop(m_book.bookId, m_book.chapterId, 0, true);
    }
    appendChatLine(QStringLiteral("有声书播放结束"));
    clearBook();
}

// 停止播书：停保活、停播放、按连接状决定是否上行 finish=false 的 STOP（FB-438）。
void CloudPage::stopBook()
{
    m_bookPingTimer->stop();
    m_bookWaitTimer->stop();
    m_player->stopBook();
    // 业务条件：还连着且有当前书，才上行「停止」帧。
    if (m_client->isConnected() && !m_book.bookId.isEmpty())
    {
        m_client->bookStop(m_book.bookId, m_book.chapterId, 0, false);
    }
    appendChatLine(QStringLiteral("有声书已停止"));
    clearBook();
}

// 清掉当前书参数与下载句柄；不动上行帧，调用方决定发什么。
void CloudPage::clearBook()
{
    m_book = BookState();
    m_bookTempPath.clear();
    // 先摘成员再 abort：abort() 会同步触发 finished，重入时不能还看到旧指针。
    QNetworkReply *reply = m_bookReply;
    QFile *file = m_bookFile;
    m_bookReply = nullptr;
    m_bookFile = nullptr;
    if (reply != nullptr)
    {
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (file != nullptr)
    {
        file->close();
        file->deleteLater();
    }
}
}