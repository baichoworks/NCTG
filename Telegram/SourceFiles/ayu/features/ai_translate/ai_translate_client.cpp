// NCTG AI Translate OpenAI-compatible HTTP Client
#include "ayu/features/ai_translate/ai_translate_client.h"

#include "ayu/features/ai_translate/ai_translate_storage.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "mtproto/mtproto_proxy_data.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QRegularExpression>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtNetwork/QNetworkProxy>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

namespace Ayu::AiTranslate {
namespace {

QString ExtractErrorMessage(const QByteArray &body, const QString &fallback) {
	QJsonParseError err{};
	const auto doc = QJsonDocument::fromJson(body, &err);
	if (err.error == QJsonParseError::NoError && doc.isObject()) {
		const auto root = doc.object();
		if (root.value(u"error"_q).isObject()) {
			const auto msg = root.value(u"error"_q)
				.toObject()
				.value(u"message"_q)
				.toString()
				.trimmed();
			if (!msg.isEmpty()) {
				return msg;
			}
		} else if (root.value(u"error"_q).isString()) {
			const auto msg = root.value(u"error"_q).toString().trimmed();
			if (!msg.isEmpty()) {
				return msg;
			}
		} else if (root.value(u"message"_q).isString()) {
			const auto msg = root.value(u"message"_q).toString().trimmed();
			if (!msg.isEmpty()) {
				return msg;
			}
		}
	}
	const auto text = QString::fromUtf8(body).trimmed();
	if (!text.isEmpty() && text.size() <= 300) {
		return text;
	}
	return fallback.isEmpty() ? u"接口返回错误"_q : fallback;
}

QString StripCodeFences(const QString &raw) {
	auto s = raw.trimmed();
	if (s.startsWith(u"```"_q)) {
		const auto nl = s.indexOf(QLatin1Char('\n'));
		if (nl > 0) {
			s = s.mid(nl + 1);
		}
		if (s.endsWith(u"```"_q)) {
			s.chop(3);
		}
		s = s.trimmed();
	}
	return s;
}

int ParseRetryAfter(QNetworkReply *reply) {
	const auto raw = reply->rawHeader("Retry-After").trimmed();
	bool ok = false;
	const auto secs = raw.toInt(&ok);
	return (ok && secs > 0) ? std::min(secs, 120) : 0;
}

} // namespace

QString StripThinkTags(const QString &input) {
	auto s = input;
	while (true) {
		const auto start = s.indexOf(u"<think>"_q, 0, Qt::CaseInsensitive);
		if (start < 0) {
			break;
		}
		const auto end = s.indexOf(u"</think>"_q, start, Qt::CaseInsensitive);
		if (end < 0) {
			s.remove(start, s.size() - start);
			break;
		}
		s.remove(start, (end + 8) - start);
	}
	// Handle case where only </think> appears (reasoning streamed without open tag)
	const auto orphanEnd = s.indexOf(u"</think>"_q, 0, Qt::CaseInsensitive);
	if (orphanEnd >= 0) {
		s = s.mid(orphanEnd + 8);
	}
	return s.trimmed();
}

Client &Client::Instance() {
	static Client instance;
	return instance;
}

Client::Client() = default;

void Client::syncProxy() {
	if (Core::App().settings().proxy().isEnabled()) {
		const auto proxy = Core::App().settings().proxy().selected();
		if (proxy.type == MTP::ProxyData::Type::Socks5
			|| proxy.type == MTP::ProxyData::Type::Http) {
			_nam.setProxy(ToNetworkProxy(ToDirectIpProxy(proxy)));
			return;
		}
	}
	_nam.setProxy(QNetworkProxy::DefaultProxy);
}

QString Client::normalizedBaseUrl() const {
	auto url = Storage::Instance().settings().baseUrl.trimmed();
	while (url.endsWith(QLatin1Char('/'))) {
		url.chop(1);
	}
	return url;
}

void Client::fetchModels(Fn<void(QStringList models, QString error)> done) {
	const auto cfg = Storage::Instance().settings();
	if (cfg.baseUrl.trimmed().isEmpty() || cfg.apiKey.trimmed().isEmpty()) {
		if (done) {
			done({}, u"请先填写接口地址和 API 密钥"_q);
		}
		return;
	}
	syncProxy();

	QNetworkRequest req(QUrl(normalizedBaseUrl() + u"/models"_q));
	req.setRawHeader("Authorization", "Bearer " + cfg.apiKey.trimmed().toUtf8());
	req.setHeader(QNetworkRequest::ContentTypeHeader, u"application/json"_q);

	const auto reply = _nam.get(req);
	const auto timer = new QTimer(reply);
	timer->setSingleShot(true);
	const auto timedOut = std::make_shared<bool>(false);
	connect(timer, &QTimer::timeout, reply, [=] {
		*timedOut = true;
		reply->abort();
	});
	timer->start(std::clamp(cfg.timeoutSeconds, 10, 120) * 1000);

	connect(reply, &QNetworkReply::finished, this, [=] {
		timer->stop();
		const auto status = reply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const auto body = reply->readAll();
		const auto netErr = reply->error();
		const auto errStr = reply->errorString();
		reply->deleteLater();

		if (*timedOut) {
			if (done) done({}, u"请求超时"_q);
			return;
		}
		if (netErr != QNetworkReply::NoError || (status >= 400)) {
			const auto msg = ExtractErrorMessage(body, errStr);
			const auto finalErr = (status > 0)
				? u"HTTP %1：%2"_q.arg(status).arg(msg)
				: msg;
			if (done) done({}, finalErr);
			return;
		}

		QJsonParseError parseErr{};
		const auto doc = QJsonDocument::fromJson(body, &parseErr);
		if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
			if (done) done({}, u"接口返回的不是 JSON"_q);
			return;
		}
		const auto data = doc.object().value(u"data"_q).toArray();
		QStringList models;
		for (const auto &item : data) {
			const auto id = item.toObject().value(u"id"_q).toString().trimmed();
			if (!id.isEmpty()) {
				models.push_back(id);
			}
		}
		models.removeDuplicates();
		models.sort(Qt::CaseInsensitive);
		if (models.isEmpty()) {
			if (done) done({}, u"接口没有返回模型列表"_q);
			return;
		}
		if (done) done(models, QString());
	});
}

void Client::chatCompletion(
		const QString &systemPrompt,
		const QString &userPrompt,
		Fn<void(CompletionResult result)> done,
		bool forceNoStream,
		bool forceNoReasoning) {
	const auto cfg = Storage::Instance().settings();
	if (!cfg.isConfigured()) {
		if (done) {
			done({ .error = u"还没有配置模型（接口地址、密钥、模型名）"_q });
		}
		return;
	}
	syncProxy();

	QJsonArray messages;
	if (!systemPrompt.isEmpty()) {
		messages.push_back(QJsonObject{
			{ u"role"_q, u"system"_q },
			{ u"content"_q, systemPrompt },
		});
	}
	messages.push_back(QJsonObject{
		{ u"role"_q, u"user"_q },
		{ u"content"_q, userPrompt },
	});

	QJsonObject payload;
	payload.insert(u"model"_q, cfg.model.trimmed());
	payload.insert(u"messages"_q, messages);
	payload.insert(u"stream"_q, !forceNoStream);
	if (!forceNoReasoning && !cfg.reasoningEffort.trimmed().isEmpty()) {
		payload.insert(u"reasoning_effort"_q, cfg.reasoningEffort.trimmed());
	}

	QNetworkRequest req(QUrl(normalizedBaseUrl() + u"/chat/completions"_q));
	req.setRawHeader("Authorization", "Bearer " + cfg.apiKey.trimmed().toUtf8());
	req.setHeader(QNetworkRequest::ContentTypeHeader, u"application/json"_q);

	const auto reply = _nam.post(
		req,
		QJsonDocument(payload).toJson(QJsonDocument::Compact));

	const auto timer = new QTimer(reply);
	timer->setSingleShot(true);
	const auto timedOut = std::make_shared<bool>(false);
	const auto rawBuffer = std::make_shared<QByteArray>();
	const auto sseBuffer = std::make_shared<QByteArray>();
	const auto sseContent = std::make_shared<QString>();
	const auto sawSse = std::make_shared<bool>(false);

	const auto resetTimeout = [=] {
		timer->start(std::clamp(cfg.timeoutSeconds, 10, 180) * 1000);
	};
	connect(timer, &QTimer::timeout, reply, [=] {
		*timedOut = true;
		reply->abort();
	});
	resetTimeout();

	const auto parseSseChunk = [=](const QByteArray &chunk) {
		sseBuffer->append(chunk);
		while (true) {
			const auto idx = sseBuffer->indexOf('\n');
			if (idx < 0) {
				break;
			}
			auto line = sseBuffer->left(idx).trimmed();
			sseBuffer->remove(0, idx + 1);
			if (!line.startsWith("data:")) {
				continue;
			}
			*sawSse = true;
			const auto dataPart = line.mid(5).trimmed();
			if (dataPart.isEmpty() || dataPart == "[DONE]") {
				continue;
			}
			QJsonParseError err{};
			const auto doc = QJsonDocument::fromJson(dataPart, &err);
			if (err.error != QJsonParseError::NoError || !doc.isObject()) {
				continue;
			}
			const auto choices = doc.object().value(u"choices"_q).toArray();
			if (choices.isEmpty()) {
				continue;
			}
			const auto c0 = choices.first().toObject();
			const auto delta = c0.value(u"delta"_q).toObject();
			const auto piece = delta.value(u"content"_q).toString();
			if (!piece.isEmpty()) {
				sseContent->append(piece);
			}
		}
	};

	connect(reply, &QNetworkReply::readyRead, this, [=] {
		resetTimeout();
		const auto chunk = reply->readAll();
		rawBuffer->append(chunk);
		if (!forceNoStream) {
			parseSseChunk(chunk);
		}
	});

	connect(reply, &QNetworkReply::finished, this, [=] {
		timer->stop();
		const auto tail = reply->readAll();
		if (!tail.isEmpty()) {
			rawBuffer->append(tail);
			if (!forceNoStream) {
				parseSseChunk(tail);
			}
		}
		if (!forceNoStream && !sseBuffer->isEmpty()) {
			parseSseChunk("\n");
		}

		const auto status = reply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const auto retryAfter = ParseRetryAfter(reply);
		const auto netErr = reply->error();
		const auto errStr = reply->errorString();
		reply->deleteLater();

		if (*timedOut) {
			if (done) {
				done({ .error = u"请求超时"_q, .httpStatus = status });
			}
			return;
		}

		if (netErr != QNetworkReply::NoError || status >= 400) {
			const auto msg = ExtractErrorMessage(*rawBuffer, errStr);
			static const QRegularExpression kUnsupportedRx(
				u"reasoning|\\bstream\\b|unsupported|unrecognized|unknown (field|param)|extra (inputs|fields)|not (permitted|allowed)"_q,
				QRegularExpression::CaseInsensitiveOption);
			static const QRegularExpression kStreamRx(
				u"\\bstream\\b"_q,
				QRegularExpression::CaseInsensitiveOption);

			if ((status == 400 || status == 422) && kUnsupportedRx.match(msg).hasMatch()) {
				if (!forceNoReasoning && !cfg.reasoningEffort.trimmed().isEmpty()
					&& !kStreamRx.match(msg).hasMatch()) {
					chatCompletion(
						systemPrompt,
						userPrompt,
						done,
						forceNoStream,
						true);
					return;
				}
				if (!forceNoStream) {
					chatCompletion(
						systemPrompt,
						userPrompt,
						done,
						true,
						forceNoReasoning || !cfg.reasoningEffort.trimmed().isEmpty());
					return;
				}
			}

			const auto finalErr = (status > 0)
				? u"HTTP %1：%2"_q.arg(status).arg(msg)
				: msg;
			if (done) {
				done({
					.error = finalErr,
					.httpStatus = status,
					.retryAfterSeconds = retryAfter,
				});
			}
			return;
		}

		QString finalContent;
		if (*sawSse) {
			finalContent = StripThinkTags(*sseContent);
		} else {
			QJsonParseError err{};
			const auto doc = QJsonDocument::fromJson(*rawBuffer, &err);
			if (err.error != QJsonParseError::NoError || !doc.isObject()) {
				if (done) {
					done({ .error = u"接口返回的不是 JSON"_q, .httpStatus = status });
				}
				return;
			}
			const auto root = doc.object();
			if (root.contains(u"error"_q)) {
				if (done) {
					done({
						.error = ExtractErrorMessage(*rawBuffer, u"接口返回错误"_q),
						.httpStatus = status,
					});
				}
				return;
			}
			const auto choices = root.value(u"choices"_q).toArray();
			if (choices.isEmpty()) {
				if (done) {
					done({ .error = u"接口没有返回结果"_q, .httpStatus = status });
				}
				return;
			}
			const auto c0 = choices.first().toObject();
			const auto msgObj = c0.value(u"message"_q).toObject();
			finalContent = StripThinkTags(msgObj.value(u"content"_q).toString());
		}

		if (finalContent.isEmpty()) {
			if (done) {
				done({ .error = u"模型返回了空内容"_q, .httpStatus = status });
			}
			return;
		}
		if (done) {
			done({ .content = finalContent, .httpStatus = status });
		}
	});
}

void Client::testConnection(Fn<void(QString reply, QString error)> done) {
	chatCompletion(
		u"Translate the user's message into English. Answer with only the translation."_q,
		u"你好，很高兴认识你。"_q,
		[=](CompletionResult res) {
			if (done) {
				done(res.content, res.error);
			}
		});
}

void Client::translateIncomingBatch(
		const std::vector<BatchItem> &items,
		const std::vector<QString> &contextLines,
		Fn<void(BatchResult result)> done) {
	if (items.empty()) {
		if (done) done({});
		return;
	}
	const auto cfg = Storage::Instance().settings();
	QString systemPrompt = QString::fromUtf8(
		"You are a professional translator built into a Telegram chat client. "
		"Translate every value of the JSON object the user gives you into %1.\n"
		"Rules:\n"
		"- Keep the meaning, tone, slang and level of formality.\n"
		"- These are casual chats between a seller and customers, often written by non-native speakers. "
		"Write natural, colloquial %1 that a native speaker would really say, and translate what each idiom "
		"or awkward phrase means in this conversation, not word by word (in a deal, \"make a trust\" means "
		"building trust, not a legal trust).\n"
		"- Translate each value faithfully and completely. The conversation is ONLY for understanding pronouns, "
		"jargon and abbreviations: never add, drop or replace words with content taken from it, and never answer "
		"or summarize the values.\n"
		"- Keep URLs, @usernames, #hashtags, numbers, prices, code, product names and emoji unchanged.\n"
		"- If a value is already written in %1, use null for it.\n"
		"- Never return a value unchanged in its own language. Typos, slang and broken grammar are no reason to "
		"skip it: translate what the sender meant.\n"
		"- Answer with ONLY a JSON object with the same %2 keys, each mapped to its translation (a string) or "
		"null, in the same order. No explanations, no markdown.")
		.arg(u"Simplified Chinese"_q)
		.arg(items.size());

	if (!cfg.customPrompt.trimmed().isEmpty()) {
		systemPrompt += u"\n\nAdditional instructions from the user (terminology, tone, style) - follow them:\n"_q
			+ cfg.customPrompt.trimmed();
	}

	QString userPrompt;
	if (!contextLines.empty()) {
		userPrompt += u"Recent conversation (context only, do not translate):\n"_q;
		for (const auto &line : contextLines) {
			userPrompt += line + u"\n"_q;
		}
		userPrompt += u"\n"_q;
	}
	QJsonObject toTranslate;
	for (const auto &it : items) {
		toTranslate.insert(it.key, it.text);
	}
	userPrompt += u"Values to translate:\n"_q
		+ QString::fromUtf8(
			QJsonDocument(toTranslate).toJson(QJsonDocument::Indented));

	chatCompletion(systemPrompt, userPrompt, [=](CompletionResult res) {
		BatchResult out;
		out.httpStatus = res.httpStatus;
		out.retryAfterSeconds = res.retryAfterSeconds;
		if (!res.error.isEmpty()) {
			static const QRegularExpression kFilterRx(
				u"context|length|too long|token|safety|moderation|policy|content.?filter|blocked"_q,
				QRegularExpression::CaseInsensitiveOption);
			out.contentFiltered = kFilterRx.match(res.error).hasMatch();
			out.error = res.error;
			if (done) done(std::move(out));
			return;
		}

		auto cleaned = StripCodeFences(res.content);
		QJsonParseError err{};
		auto doc = QJsonDocument::fromJson(cleaned.toUtf8(), &err);
		if ((err.error != QJsonParseError::NoError || !doc.isObject())) {
			const auto firstBrace = cleaned.indexOf(QLatin1Char('{'));
			const auto lastBrace = cleaned.lastIndexOf(QLatin1Char('}'));
			if (firstBrace >= 0 && lastBrace > firstBrace) {
				doc = QJsonDocument::fromJson(
					cleaned.mid(firstBrace, lastBrace - firstBrace + 1).toUtf8(),
					&err);
			}
		}

		if (err.error != QJsonParseError::NoError || !doc.isObject()) {
			// Fallback for single item when model returns raw text instead of JSON
			if (items.size() == 1 && !cleaned.isEmpty()) {
				if (cleaned.compare(u"null"_q, Qt::CaseInsensitive) == 0) {
					out.translations[items[0].key] = std::nullopt;
				} else if (cleaned.trimmed() == items[0].text.trimmed()) {
					out.error = u"模型没有翻译，原样返回了原文"_q;
				} else {
					out.translations[items[0].key] = cleaned;
				}
				if (done) done(std::move(out));
				return;
			}
			out.error = u"模型返回的格式不正确"_q;
			if (done) done(std::move(out));
			return;
		}

		const auto obj = doc.object();
		for (const auto &it : items) {
			if (!obj.contains(it.key)) {
				continue;
			}
			const auto val = obj.value(it.key);
			if (val.isNull() || val.isUndefined()) {
				out.translations[it.key] = std::nullopt;
			} else if (val.isString()) {
				const auto tr = val.toString().trimmed();
				if (tr.isEmpty()) {
					out.translations[it.key] = std::nullopt;
				} else if (tr == it.text.trimmed() && items.size() == 1) {
					out.error = u"模型没有翻译，原样返回了原文"_q;
				} else {
					out.translations[it.key] = tr;
				}
			}
		}
		if (done) done(std::move(out));
	});
}

void Client::translateOutgoing(
		const QString &text,
		const QString &targetLangCode,
		const QString &referenceMessage,
		const std::vector<QString> &contextLines,
		Fn<void(QString translated, QString error)> done) {
	const auto cfg = Storage::Instance().settings();
	QString targetRule;
	const auto englishLang = LanguageEnglishName(targetLangCode);
	if (!englishLang.isEmpty()) {
		targetRule = u"Translate the user's message into %1."_q.arg(englishLang);
	} else {
		targetRule = QString::fromUtf8(
			"Pick the target language like this:\n"
			"1. Detect the language of the REFERENCE message below (the other side's message the user is answering) "
			"and translate into exactly that language. The other side may switch languages at any time, so the "
			"reference message always wins over older messages.\n"
			"2. Only if the reference message is too short to tell (emoji, numbers, 'ok', a link), use the language "
			"of the other side's most recent messages in the conversation.\n"
			"3. If it still can not be determined, use English.");
	}

	QString systemPrompt = QString::fromUtf8(
		"You are a professional translator built into a Telegram chat client. "
		"The user writes a chat message (usually in Chinese) and you translate it so it can be sent to the other side.\n")
		+ targetRule
		+ QString::fromUtf8(
			"\nRules:\n"
			"- Translate the message faithfully and completely: every part of it, nothing more. The conversation is ONLY "
			"for choosing the language and understanding what vague words refer to; never replace the message with words, "
			"names or answers taken from the conversation. Short or vague messages (e.g. '还是什么的', '好的', '嗯') must stay "
			"short and vague in the translation.\n"
			"- Write it the way a native speaker would naturally say it in a chat, keeping the user's tone and intent.\n"
			"- Keep URLs, @usernames, #hashtags, numbers, prices, code, product names and emoji unchanged.\n"
			"- Keep line breaks.\n"
			"- Keep placeholder tokens like ⟦0⟧ exactly as written (they are names and emoji), each once, at the matching place.\n"
			"- Answer with ONLY the translated message. No quotes, no language name, no explanations, no notes.");

	if (!cfg.customPrompt.trimmed().isEmpty()) {
		systemPrompt += u"\n\nAdditional instructions from the user (terminology, tone, style) - follow them:\n"_q
			+ cfg.customPrompt.trimmed();
	}

	QString userPrompt;
	if (!contextLines.empty()) {
		userPrompt += u"Recent conversation, oldest first (context only):\n"_q;
		for (const auto &line : contextLines) {
			userPrompt += line + u"\n"_q;
		}
		userPrompt += u"\n"_q;
	}
	if (!referenceMessage.trimmed().isEmpty()) {
		userPrompt += u"REFERENCE message (decides the target language):\n"_q
			+ referenceMessage.trimmed()
			+ u"\n\n"_q;
	}
	userPrompt += u"Message to translate:\n"_q + text;

	chatCompletion(systemPrompt, userPrompt, [=](CompletionResult res) {
		if (!res.error.isEmpty()) {
			if (done) done(QString(), res.error);
			return;
		}
		if (done) done(res.content.trimmed(), QString());
	});
}

void Client::summarizeChat(
		const QString &chatTitle,
		const QString &myName,
		bool unreadOnly,
		const std::vector<QString> &formattedMessages,
		Fn<void(QString summary, QString error)> done) {
	const auto cfg = Storage::Instance().settings();
	QString systemPrompt = QString::fromUtf8(
		"你是内置在 Telegram 客户端里的助手，帮用户快速看懂一个聊天里发生了什么。"
		"用户在各种外语群和私聊里做生意，名字是「%1」，消息里的「我」就是用户。\n"
		"请用简体中文回答，格式如下（没有内容的部分写「无」）：\n"
		"【概括】一两句话说清楚聊了什么。\n"
		"【要点】最多 8 条，每条写明是谁说的。\n"
		"【商机】有人询价、求购、找供应商、抱怨现有服务或提出合作需求等，逐条写出发送者和具体需求。\n"
		"【待回复】直接问用户、@用户或明显在等用户回答的消息。\n"
		"只根据消息内容回答，不要编造。不要用 Markdown 标题和加粗。")
		.arg(myName);

	if (!cfg.businessProfile.trimmed().isEmpty()) {
		systemPrompt += u"\n\n用户的业务资料：\n"_q + cfg.businessProfile.trimmed();
	}

	QString joined;
	for (const auto &line : formattedMessages) {
		joined += line;
	}
	const auto userPrompt = u"聊天：%1\n以下是%2条%3消息，按时间先后：\n%4"_q
		.arg(chatTitle)
		.arg(formattedMessages.size())
		.arg(unreadOnly ? u"未读"_q : u"最近的"_q)
		.arg(joined);

	chatCompletion(systemPrompt, userPrompt, [=](CompletionResult res) {
		if (!res.error.isEmpty()) {
			if (done) done(QString(), res.error);
			return;
		}
		if (res.content.trimmed().isEmpty()) {
			if (done) done(QString(), u"模型没有返回内容。"_q);
			return;
		}
		if (done) done(res.content.trimmed(), QString());
	});
}

void Client::generateSalesReply(
		const QString &chatTitle,
		const QString &referenceMessage,
		const std::vector<QString> &contextLines,
		const QString &previousDraft,
		Fn<void(SalesReplyResult result)> done) {
	const auto cfg = Storage::Instance().settings();
	const auto profile = cfg.businessProfile.trimmed().isEmpty()
		? u"（用户还没有填写业务资料）"_q
		: cfg.businessProfile.trimmed();

	QString systemPrompt = QString::fromUtf8(
		"你是用户的销售助理，内置在 Telegram 客户端里。用户在各种外语群和私聊里做生意，你根据聊天记录替用户写下一条要发出的回复。\n"
		"业务资料（只能用这里写明的价格、政策和承诺，没写的不要编造）：\n%1\n\n"
		"要求：\n"
		"- 用 REFERENCE 消息（客户最后说的话）的语言写回复；如果它是中文就用中文。\n"
		"- 像真人在聊天：简短、自然、友好，直接回应客户的问题，推动成交。\n"
		"- 需要用户自己确认的信息（资料里没有的价格、库存、时间），用 [待确认：…] 占位。\n"
		"- 不要 Markdown，不要引号，不要解释。\n"
		"输出格式（严格遵守）：先写回复正文；然后单独一行写 ===；然后写这条回复的中文意思（回复本身是中文就写「同上」）。")
		.arg(profile);

	if (!cfg.customPrompt.trimmed().isEmpty()) {
		systemPrompt += u"\n\nAdditional instructions from the user (terminology, tone, style) - follow them:\n"_q
			+ cfg.customPrompt.trimmed();
	}

	QString userPrompt = u"聊天：%1\n最近的对话，从旧到新（「我」是用户）：\n"_q.arg(chatTitle);
	for (const auto &line : contextLines) {
		userPrompt += line + u"\n"_q;
	}
	userPrompt += u"\nREFERENCE（要回复的这条消息）：\n"_q + referenceMessage;
	if (!previousDraft.trimmed().isEmpty()) {
		userPrompt += u"\n上一次的草稿是下面这条，请换一种说法或思路：\n"_q + previousDraft.trimmed();
	}

	chatCompletion(systemPrompt, userPrompt, [=](CompletionResult res) {
		SalesReplyResult out;
		if (!res.error.isEmpty()) {
			out.error = res.error;
			if (done) done(std::move(out));
			return;
		}
		static const QRegularExpression kSepRx(
			u"^\\s*===+\\s*$"_q,
			QRegularExpression::MultilineOption);
		const auto m = kSepRx.match(res.content);
		if (m.hasMatch()) {
			out.draft = res.content.left(m.capturedStart()).trimmed();
			out.chineseMeaning = res.content.mid(m.capturedEnd()).trimmed();
		} else {
			out.draft = res.content.trimmed();
		}
		if (out.draft.isEmpty()) {
			out.error = u"模型没有返回内容。"_q;
		}
		if (done) done(std::move(out));
	});
}

} // namespace Ayu::AiTranslate
