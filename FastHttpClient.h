#pragma once

#include "AiAdapters.h"

#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <functional>

class QNetworkAccessManager;
class QNetworkReply;

namespace AiAgent {

struct FastHttpRequest {
    QString endpoint;
    QString apiKey;
    QString model;
    QString systemPrompt;
    QString userPrompt;
    int maxTokens = 2048;
    double temperature = 0.2;
    int timeoutMs = 25000;
};

struct FastHttpResult {
    QString text;
    QString error;
    AiUsage usage;
    int httpStatus = 0;
    bool ok() const { return error.isEmpty(); }
};

// Lightweight HTTP client for OpenAI-compatible (OpenRouter, Ollama /v1, MLX, vLLM)
// and Ollama /api/chat endpoints used by the hybrid Fast tier.
class FastHttpClient : public QObject {
    Q_OBJECT
public:
    explicit FastHttpClient(QObject *parent = nullptr);
    ~FastHttpClient() override;

    static QJsonObject buildChatPayload(const FastHttpRequest &req);
    static FastHttpResult parseChatResponse(const QByteArray &body, int httpStatus = 200);

    bool isRunning() const;
    void send(const FastHttpRequest &req, std::function<void(const FastHttpResult &)> done);
    void cancel();

private:
    QNetworkAccessManager *m_net = nullptr;
    QPointer<QNetworkReply> m_inFlight;
    quint64 m_seq = 0;
    bool m_mockRunning = false;
};

} // namespace AiAgent
