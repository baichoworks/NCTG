// NCTG AI Translate Storage (JSON config with DPAPI, SQLite cache, Leads log)
#pragma once

#include <QtCore/QString>
#include <QtCore/QStringList>

#include <map>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

struct sqlite3;

namespace Ayu::AiTranslate {

struct SettingsData {
	QString baseUrl = u"https://api.openai.com/v1"_q;
	QString apiKey;
	QString model = u"gpt-4o-mini"_q;
	QString customPrompt;
	QString reasoningEffort = u"low"_q;
	int contextSize = 6;
	int timeoutSeconds = 45;
	bool autoPrivate = false;
	QString businessProfile;
	QString quickReplies;
	QString leadKeywords;

	[[nodiscard]] bool isConfigured() const {
		return !baseUrl.trimmed().isEmpty()
			&& !apiKey.trimmed().isEmpty()
			&& !model.trimmed().isEmpty();
	}
};

struct ChatConfig {
	qint64 userId = 0;
	qint64 peerId = 0;
	bool incomingEnabled = false;
	bool outgoingEnabled = false;
	QString outgoingLang;
	bool autoDisabled = false;
};

struct TranslationEntry {
	QString text;
	bool skipped = false;
	bool found = false;
};

struct LeadRecord {
	qint64 session = 0;
	qint64 peer = 0;
	qint64 msg = 0;
	QString chat;
	QString from;
	QString text;
	QString keyword;
	qint64 date = 0;
};

struct LanguageOption {
	QString code;
	QString label;
	QString englishName;
};

[[nodiscard]] const std::vector<LanguageOption> &SupportedLanguages();
[[nodiscard]] QString LanguageLabel(const QString &code);
[[nodiscard]] QString LanguageEnglishName(const QString &code);

[[nodiscard]] QString StripLinksAndMentions(const QString &text);
[[nodiscard]] bool IsMostlyChinese(const QString &text);
[[nodiscard]] bool IsClearlyForeign(const QString &text);
[[nodiscard]] bool ShouldSkipIncomingTranslation(const QString &text);
[[nodiscard]] QStringList ParseQuickReplies(const QString &raw);
[[nodiscard]] QStringList ParseLeadKeywords(const QString &raw);
[[nodiscard]] QString MatchLeadKeyword(
	const QString &text,
	const QString &keywordsRaw);
[[nodiscard]] QString FormatWaitDuration(qint64 seconds);

class Storage final {
public:
	static Storage &Instance();

	void initialize();

	[[nodiscard]] SettingsData settings() const;
	void saveSettings(const SettingsData &data);
	[[nodiscard]] rpl::producer<> settingsChanged() const;

	[[nodiscard]] ChatConfig chatConfig(qint64 userId, qint64 peerId);
	void setChatConfig(const ChatConfig &config);
	[[nodiscard]] rpl::producer<std::pair<qint64, qint64>> chatConfigChanged() const;

	[[nodiscard]] TranslationEntry getTranslation(
		qint64 userId,
		qint64 peerId,
		qint64 messageId);
	void saveTranslation(
		qint64 userId,
		qint64 peerId,
		qint64 messageId,
		const QString &translation,
		bool skipped);
	void removeTranslation(
		qint64 userId,
		qint64 peerId,
		qint64 messageId);

	[[nodiscard]] std::vector<LeadRecord> leads() const;
	bool addLead(const LeadRecord &record);
	void clearLeads();
	[[nodiscard]] rpl::producer<> leadsChanged() const;

private:
	Storage() = default;
	~Storage();

	struct MsgKey {
		qint64 userId = 0;
		qint64 peerId = 0;
		qint64 messageId = 0;
		auto operator<=>(const MsgKey &) const = default;
	};

	void ensureInitializedLocked();
	void loadSettingsLocked();
	void writeSettingsLocked() const;
	void openDatabaseLocked();
	void loadChatConfigsLocked();
	void loadLeadsLocked();
	void writeLeadsLocked() const;

	mutable std::mutex _mutex;
	bool _initialized = false;
	sqlite3 *_db = nullptr;

	SettingsData _settings;
	std::map<std::pair<qint64, qint64>, ChatConfig> _chatConfigs;
	std::map<MsgKey, TranslationEntry> _translationCache;
	std::vector<LeadRecord> _leads;

	rpl::event_stream<> _settingsChanged;
	rpl::event_stream<std::pair<qint64, qint64>> _chatConfigChanged;
	rpl::event_stream<> _leadsChanged;
};

} // namespace Ayu::AiTranslate
