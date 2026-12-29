// NCTG AI Translate OpenAI-compatible HTTP Client
#pragma once

#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtNetwork/QNetworkAccessManager>

#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace Ayu::AiTranslate {

[[nodiscard]] QString StripThinkTags(const QString &input);

class Client final : public QObject {
public:
	static Client &Instance();

	struct CompletionResult {
		QString content;
		QString error;
		int httpStatus = 0;
		int retryAfterSeconds = 0;
	};

	struct BatchItem {
		QString key;
		QString text;
	};

	struct BatchResult {
		// key -> optional translation (nullopt = skipped / already Chinese)
		std::map<QString, std::optional<QString>> translations;
		QString error;
		int httpStatus = 0;
		int retryAfterSeconds = 0;
		bool contentFiltered = false;
	};

	struct SalesReplyResult {
		QString draft;
		QString chineseMeaning;
		QString error;
	};

	void fetchModels(Fn<void(QStringList models, QString error)> done);
	void testConnection(Fn<void(QString reply, QString error)> done);

	void translateIncomingBatch(
		const std::vector<BatchItem> &items,
		const std::vector<QString> &contextLines,
		Fn<void(BatchResult result)> done);

	void translateOutgoing(
		const QString &text,
		const QString &targetLangCode,
		const QString &referenceMessage,
		const std::vector<QString> &contextLines,
		Fn<void(QString translated, QString error)> done);

	void summarizeChat(
		const QString &chatTitle,
		const QString &myName,
		bool unreadOnly,
		const std::vector<QString> &formattedMessages,
		Fn<void(QString summary, QString error)> done);

	void generateSalesReply(
		const QString &chatTitle,
		const QString &referenceMessage,
		const std::vector<QString> &contextLines,
		const QString &previousDraft,
		Fn<void(SalesReplyResult result)> done);

	void chatCompletion(
		const QString &systemPrompt,
		const QString &userPrompt,
		Fn<void(CompletionResult result)> done,
		bool forceNoStream = false,
		bool forceNoReasoning = false);

private:
	Client();

	void syncProxy();
	[[nodiscard]] QString normalizedBaseUrl() const;

	QNetworkAccessManager _nam;
};

} // namespace Ayu::AiTranslate
