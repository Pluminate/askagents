#include "FastHttpClient.h"
#include "AiMockBackend.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

namespace AiAgent {

FastHttpClient::FastHttpClient(QObject *parent) : QObject(parent) {}

FastHttpClient::~FastHttpClient() {
    cancel();
}

bool FastHttpClient::isRunning() const {
    if (m_mockRunning) return true;
    return m_inFlight && m_inFlight->isRunning();
}

QJsonObject FastHttpClient::buildChatPayload(const FastHttpRequest &req) {
    QJsonArray messages;
    if (!req.systemPrompt.trimmed().isEmpty()) {
        messages.append(QJsonObject{
            {"role", "system"},
            {"content", req.systemPrompt}
        });
    }
    messages.append(QJsonObject{
        {"role", "user"},
        {"content", req.userPrompt}
    });

    if (req.endpoint.contains("/api/chat")) {
        return QJsonObject{
            {"model", req.model},
            {"messages", messages},
            {"stream", false},
            {"options", QJsonObject{
                {"num_predict", req.maxTokens},
                {"temperature", req.temperature}
            }}
        };
    }

    // OpenAI-compatible /v1/chat/completions (OpenRouter, Ollama /v1, MLX, vLLM)
    return QJsonObject{
        {"model", req.model},
        {"messages", messages},
        {"max_tokens", req.maxTokens},
        {"temperature", req.temperature},
        {"stream", false}
    };
}

FastHttpResult FastHttpClient::parseChatResponse(const QByteArray &body, int httpStatus) {
    FastHttpResult res;
    res.httpStatus = httpStatus;

    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (!doc.isObject()) {
        if (httpStatus >= 400) {
            res.error = QStringLiteral("HTTP %1: %2").arg(httpStatus).arg(QString::fromUtf8(body).left(240));
        } else {
            res.error = QStringLiteral("Invalid JSON response from HTTP model endpoint.");
        }
        return res;
    }

    const QJsonObject obj = doc.object();

    if (obj.contains("error")) {
        const QJsonValue errVal = obj.value("error");
        if (errVal.isObject()) {
            res.error = errVal.toObject().value("message").toString(QStringLiteral("HTTP model error."));
        } else {
            res.error = errVal.toString(QStringLiteral("HTTP model error."));
        }
        return res;
    }

    // OpenAI / OpenRouter format
    const QJsonArray choices = obj.value("choices").toArray();
    if (!choices.isEmpty() && choices.first().isObject()) {
        const QJsonObject c = choices.first().toObject();
        if (c.value("message").isObject()) {
            res.text = c.value("message").toObject().value("content").toString();
        } else if (c.contains("text")) {
            res.text = c.value("text").toString();
        }
    } else if (obj.value("message").isObject()) {
        // Ollama /api/chat format
        res.text = obj.value("message").toObject().value("content").toString();
    } else if (obj.contains("response")) {
        res.text = obj.value("response").toString();
    }

    if (obj.value("usage").isObject()) {
        const QJsonObject u = obj.value("usage").toObject();
        if (u.contains("prompt_tokens")) res.usage.inputTokens = u.value("prompt_tokens").toInteger(-1);
        if (u.contains("completion_tokens")) res.usage.outputTokens = u.value("completion_tokens").toInteger(-1);
        if (u.contains("cost")) res.usage.costUsd = u.value("cost").toDouble(-1.0);
    } else {
        if (obj.contains("prompt_eval_count")) res.usage.inputTokens = obj.value("prompt_eval_count").toInteger(-1);
        if (obj.contains("eval_count")) res.usage.outputTokens = obj.value("eval_count").toInteger(-1);
    }

    if (httpStatus >= 400 && res.error.isEmpty()) {
        res.error = QStringLiteral("HTTP %1 from model endpoint.").arg(httpStatus);
    } else if (res.text.isEmpty() && res.error.isEmpty()) {
        res.error = QStringLiteral("Empty response from HTTP model endpoint.");
    }
    return res;
}

void FastHttpClient::cancel() {
    ++m_seq;
    m_mockRunning = false;
    if (m_inFlight) {
        m_inFlight->abort();
        m_inFlight->deleteLater();
        m_inFlight.clear();
    }
}

void FastHttpClient::send(const FastHttpRequest &req, std::function<void(const FastHttpResult &)> done) {
    cancel();
    const quint64 seq = ++m_seq;

    if (AiMockBackend::enabled()) {
        // Same fixtures as the CLI agents, delivered in one piece like a non-streaming endpoint.
        FastHttpResult res;
        res.httpStatus = 200;
        int delayMs = 0;
        for (const AiMockBackend::Step &step : AiMockBackend::scriptFor(req.userPrompt)) {
            delayMs += step.delayMs;
            if (step.event.type == AiEventType::RateLimited) res.httpStatus = 429;
            if (step.event.type != AiEventType::Result) continue;
            if (step.event.isError) {
                res.error = step.event.text;
                if (res.httpStatus == 200) res.httpStatus = 500;
            } else {
                res.text = step.event.text;
            }
        }
        m_mockRunning = true;
        QTimer::singleShot(delayMs, this, [this, seq, res, done = std::move(done)] {
            if (seq != m_seq) return;
            m_mockRunning = false;
            done(res);
        });
        return;
    }

    if (!m_net) m_net = new QNetworkAccessManager(this);

    QNetworkRequest netReq(QUrl(req.endpoint));
    netReq.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    netReq.setTransferTimeout(req.timeoutMs);
    if (!req.apiKey.trimmed().isEmpty()) {
        netReq.setRawHeader("Authorization", QByteArray("Bearer ") + req.apiKey.trimmed().toUtf8());
    }
    if (req.endpoint.contains("openrouter.ai")) {
        netReq.setRawHeader("HTTP-Referer", "https://pluminate.dev");
        netReq.setRawHeader("X-Title", "Pluminate IDE");
    }

    const QByteArray payload = QJsonDocument(buildChatPayload(req)).toJson(QJsonDocument::Compact);
    QNetworkReply *reply = m_net->post(netReq, payload);
    m_inFlight = reply;

    connect(reply, &QNetworkReply::finished, this, [this, reply, seq, done = std::move(done)] {
        if (m_inFlight == reply) m_inFlight.clear();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        const auto netErr = reply->error();
        const QString netErrStr = reply->errorString();
        reply->deleteLater();

        if (seq != m_seq) return;

        FastHttpResult res = parseChatResponse(body, status);
        if (netErr != QNetworkReply::NoError && res.error.isEmpty()) {
            res.error = netErrStr;
        }
        done(res);
    });
}

} // namespace AiAgent
