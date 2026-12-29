// NCTG AI Translate Storage
#include "ayu/features/ai_translate/ai_translate_storage.h"

#include "ayu/libs/sqlite/sqlite3.h"
#include "base/unixtime.h"
#include "storage/localstorage.h"

#include <QtCore/QByteArray>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QRegularExpression>
#include <QtCore/QSaveFile>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dpapi.h>
#endif

namespace Ayu::AiTranslate {
namespace {

constexpr auto kMaxLeadsCount = 200;
constexpr auto kMaxMemoryCacheEntries = 8000;

QString DataDirPath() {
	return cWorkingDir() + u"tdata/"_q;
}

QString SettingsFilePath() {
	return DataDirPath() + u"ai_translate.json"_q;
}

QString DatabaseFilePath() {
	return DataDirPath() + u"ai_translate.db"_q;
}

QString LeadsFilePath() {
	return DataDirPath() + u"ai_leads.json"_q;
}

QString EncryptApiKey(const QString &plain) {
	if (plain.isEmpty()) {
		return QString();
	}
#ifdef Q_OS_WIN
	const auto utf8 = plain.toUtf8();
	DATA_BLOB inBlob{};
	inBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(utf8.data()));
	inBlob.cbData = static_cast<DWORD>(utf8.size());
	DATA_BLOB outBlob{};
	if (CryptProtectData(
			&inBlob,
			L"NCTG_AI_KEY",
			nullptr,
			nullptr,
			nullptr,
			CRYPTPROTECT_UI_FORBIDDEN,
			&outBlob)) {
		const auto encrypted = QByteArray(
			reinterpret_cast<const char*>(outBlob.pbData),
			static_cast<int>(outBlob.cbData));
		LocalFree(outBlob.pbData);
		return u"dpapi:"_q + QString::fromLatin1(encrypted.toBase64());
	}
#endif
	return plain;
}

QString DecryptApiKey(const QString &stored) {
	if (stored.isEmpty()) {
		return QString();
	}
	if (!stored.startsWith(u"dpapi:"_q)) {
		return stored;
	}
#ifdef Q_OS_WIN
	const auto b64 = stored.mid(6).toLatin1();
	const auto raw = QByteArray::fromBase64(b64);
	if (raw.isEmpty()) {
		return QString();
	}
	DATA_BLOB inBlob{};
	inBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(raw.data()));
	inBlob.cbData = static_cast<DWORD>(raw.size());
	DATA_BLOB outBlob{};
	if (CryptUnprotectData(
			&inBlob,
			nullptr,
			nullptr,
			nullptr,
			nullptr,
			CRYPTPROTECT_UI_FORBIDDEN,
			&outBlob)) {
		const auto plain = QString::fromUtf8(
			reinterpret_cast<const char*>(outBlob.pbData),
			static_cast<int>(outBlob.cbData));
		LocalFree(outBlob.pbData);
		return plain;
	}
#endif
	return QString();
}

bool IsCjkChar(QChar ch) {
	const auto u = ch.unicode();
	return (u >= 0x4E00 && u <= 0x9FFF)
		|| (u >= 0x3400 && u <= 0x4DBF)
		|| (u >= 0xF900 && u <= 0xFAFF);
}

bool IsForeignScriptLetter(QChar ch) {
	if (!ch.isLetter()) {
		return false;
	}
	return !IsCjkChar(ch);
}

} // namespace

const std::vector<LanguageOption> &SupportedLanguages() {
	static const std::vector<LanguageOption> kLanguages = {
		{ u"en"_q, u"英语 English"_q, u"English"_q },
		{ u"ja"_q, u"日语 日本語"_q, u"Japanese"_q },
		{ u"ko"_q, u"韩语 한국어"_q, u"Korean"_q },
		{ u"ru"_q, u"俄语 Русский"_q, u"Russian"_q },
		{ u"es"_q, u"西班牙语 Español"_q, u"Spanish"_q },
		{ u"pt"_q, u"葡萄牙语 Português"_q, u"Portuguese"_q },
		{ u"fr"_q, u"法语 Français"_q, u"French"_q },
		{ u"de"_q, u"德语 Deutsch"_q, u"German"_q },
		{ u"it"_q, u"意大利语 Italiano"_q, u"Italian"_q },
		{ u"vi"_q, u"越南语 Tiếng Việt"_q, u"Vietnamese"_q },
		{ u"th"_q, u"泰语 ไทย"_q, u"Thai"_q },
		{ u"id"_q, u"印尼语 Bahasa Indonesia"_q, u"Indonesian"_q },
		{ u"ms"_q, u"马来语 Bahasa Melayu"_q, u"Malay"_q },
		{ u"ar"_q, u"阿拉伯语 العربية"_q, u"Arabic"_q },
		{ u"fa"_q, u"波斯语 فارسی"_q, u"Persian"_q },
		{ u"tr"_q, u"土耳其语 Türkçe"_q, u"Turkish"_q },
		{ u"hi"_q, u"印地语 हिन्दी"_q, u"Hindi"_q },
		{ u"uk"_q, u"乌克兰语 Українська"_q, u"Ukrainian"_q },
		{ u"zh-Hant"_q, u"繁体中文"_q, u"Traditional Chinese"_q },
	};
	return kLanguages;
}

QString LanguageLabel(const QString &code) {
	if (code.trimmed().isEmpty()) {
		return u"自动识别"_q;
	}
	for (const auto &lang : SupportedLanguages()) {
		if (lang.code == code) {
			return lang.label;
		}
	}
	return code;
}

QString LanguageEnglishName(const QString &code) {
	if (code.trimmed().isEmpty()) {
		return QString();
	}
	for (const auto &lang : SupportedLanguages()) {
		if (lang.code == code) {
			return lang.englishName;
		}
	}
	return code;
}

QString StripLinksAndMentions(const QString &text) {
	static const QRegularExpression kLinkRx(u"(https?://|t\\.me/|@)\\S+"_q);
	auto cleaned = text;
	cleaned.remove(kLinkRx);
	return cleaned.trimmed();
}

bool IsMostlyChinese(const QString &text) {
	const auto cleaned = StripLinksAndMentions(text);
	int cjk = 0;
	int otherLetters = 0;
	for (const auto &ch : cleaned) {
		if (IsCjkChar(ch)) {
			++cjk;
		} else if (IsForeignScriptLetter(ch)) {
			++otherLetters;
		}
	}
	if (cjk == 0) {
		return false;
	}
	return (otherLetters == 0) || (cjk * 2 >= otherLetters);
}

bool IsClearlyForeign(const QString &text) {
	const auto cleaned = StripLinksAndMentions(text);
	int cjk = 0;
	int foreignLetters = 0;
	for (const auto &ch : cleaned) {
		if (IsCjkChar(ch)) {
			++cjk;
		} else if (IsForeignScriptLetter(ch)) {
			++foreignLetters;
		}
	}
	return (foreignLetters >= 3) && (cjk * 3 < foreignLetters);
}

bool ShouldSkipIncomingTranslation(const QString &text) {
	const auto cleaned = StripLinksAndMentions(text);
	if (cleaned.isEmpty()) {
		return true;
	}
	int cjk = 0;
	int foreignLetters = 0;
	for (const auto &ch : cleaned) {
		if (IsCjkChar(ch)) {
			++cjk;
		} else if (IsForeignScriptLetter(ch)) {
			++foreignLetters;
		}
	}
	// Pure numbers, emoji, punctuation, URLs or already Chinese
	if (foreignLetters == 0) {
		return true;
	}
	if (cjk > 0 && cjk * 2 >= foreignLetters) {
		return true;
	}
	return false;
}

QStringList ParseQuickReplies(const QString &raw) {
	static const QRegularExpression kSplitRx(u"\\r?\\n\\s*\\r?\\n"_q);
	QStringList out;
	const auto parts = raw.split(kSplitRx, Qt::SkipEmptyParts);
	for (const auto &part : parts) {
		const auto trimmed = part.trimmed();
		if (!trimmed.isEmpty()) {
			out.push_back(trimmed);
		}
	}
	return out;
}

QStringList ParseLeadKeywords(const QString &raw) {
	static const QRegularExpression kSplitRx(u"[,，;；、\\r\\n]"_q);
	QStringList out;
	const auto parts = raw.split(kSplitRx, Qt::SkipEmptyParts);
	for (const auto &part : parts) {
		const auto trimmed = part.trimmed();
		if (!trimmed.isEmpty()) {
			out.push_back(trimmed);
		}
	}
	return out;
}

QString MatchLeadKeyword(const QString &text, const QString &keywordsRaw) {
	if (text.trimmed().isEmpty() || keywordsRaw.trimmed().isEmpty()) {
		return QString();
	}
	const auto keywords = ParseLeadKeywords(keywordsRaw);
	for (const auto &kw : keywords) {
		bool isAsciiWord = true;
		for (const auto &ch : kw) {
			if (ch.unicode() > 127) {
				isAsciiWord = false;
				break;
			}
		}
		if (isAsciiWord) {
			const auto pattern = u"(?<![A-Za-z0-9_])"_q
				+ QRegularExpression::escape(kw)
				+ u"(?![A-Za-z0-9_])"_q;
			QRegularExpression rx(
				pattern,
				QRegularExpression::CaseInsensitiveOption);
			if (rx.match(text).hasMatch()) {
				return kw;
			}
		} else {
			if (text.contains(kw, Qt::CaseInsensitive)) {
				return kw;
			}
		}
	}
	return QString();
}

QString FormatWaitDuration(qint64 seconds) {
	if (seconds < 60) {
		return u"%1 分钟"_q.arg(1);
	}
	const auto mins = seconds / 60;
	if (mins < 60) {
		return u"%1 分钟"_q.arg(mins);
	}
	const auto hours = mins / 60;
	if (hours < 24) {
		return u"%1 小时"_q.arg(hours);
	}
	const auto days = hours / 24;
	return u"%1 天"_q.arg(days);
}

Storage &Storage::Instance() {
	static Storage instance;
	return instance;
}

Storage::~Storage() {
	std::lock_guard lock(_mutex);
	if (_db) {
		sqlite3_close(_db);
		_db = nullptr;
	}
}

void Storage::initialize() {
	std::lock_guard lock(_mutex);
	ensureInitializedLocked();
}

void Storage::ensureInitializedLocked() {
	if (_initialized) {
		return;
	}
	_initialized = true;
	QDir().mkpath(DataDirPath());
	loadSettingsLocked();
	openDatabaseLocked();
	loadChatConfigsLocked();
	loadLeadsLocked();
}

void Storage::loadSettingsLocked() {
	QFile file(SettingsFilePath());
	if (!file.exists() || !file.open(QIODevice::ReadOnly)) {
		return;
	}
	QJsonParseError err{};
	const auto doc = QJsonDocument::fromJson(file.readAll(), &err);
	if (err.error != QJsonParseError::NoError || !doc.isObject()) {
		return;
	}
	const auto obj = doc.object();
	if (obj.contains(u"baseUrl"_q)) {
		_settings.baseUrl = obj.value(u"baseUrl"_q).toString().trimmed();
	}
	if (_settings.baseUrl.isEmpty()) {
		_settings.baseUrl = u"https://api.openai.com/v1"_q;
	}
	if (obj.contains(u"apiKey"_q)) {
		_settings.apiKey = DecryptApiKey(obj.value(u"apiKey"_q).toString());
	}
	if (obj.contains(u"model"_q)) {
		_settings.model = obj.value(u"model"_q).toString().trimmed();
	}
	if (_settings.model.isEmpty()) {
		_settings.model = u"gpt-4o-mini"_q;
	}
	if (obj.contains(u"customPrompt"_q)) {
		_settings.customPrompt = obj.value(u"customPrompt"_q).toString();
	}
	if (obj.contains(u"reasoningEffort"_q)) {
		_settings.reasoningEffort = obj.value(u"reasoningEffort"_q).toString();
	}
	if (obj.contains(u"contextSize"_q)) {
		_settings.contextSize = std::clamp(
			obj.value(u"contextSize"_q).toInt(6),
			0,
			30);
	}
	if (obj.contains(u"timeoutSeconds"_q)) {
		_settings.timeoutSeconds = std::clamp(
			obj.value(u"timeoutSeconds"_q).toInt(45),
			10,
			180);
	}
	if (obj.contains(u"autoPrivate"_q)) {
		_settings.autoPrivate = obj.value(u"autoPrivate"_q).toBool(false);
	}
	if (obj.contains(u"businessProfile"_q)) {
		_settings.businessProfile = obj.value(u"businessProfile"_q).toString();
	}
	if (obj.contains(u"quickReplies"_q)) {
		_settings.quickReplies = obj.value(u"quickReplies"_q).toString();
	}
	if (obj.contains(u"leadKeywords"_q)) {
		_settings.leadKeywords = obj.value(u"leadKeywords"_q).toString();
	}
}

void Storage::writeSettingsLocked() const {
	QDir().mkpath(DataDirPath());
	QJsonObject obj;
	obj.insert(u"baseUrl"_q, _settings.baseUrl);
	obj.insert(u"apiKey"_q, EncryptApiKey(_settings.apiKey));
	obj.insert(u"model"_q, _settings.model);
	obj.insert(u"customPrompt"_q, _settings.customPrompt);
	obj.insert(u"reasoningEffort"_q, _settings.reasoningEffort);
	obj.insert(u"contextSize"_q, _settings.contextSize);
	obj.insert(u"timeoutSeconds"_q, _settings.timeoutSeconds);
	obj.insert(u"autoPrivate"_q, _settings.autoPrivate);
	obj.insert(u"businessProfile"_q, _settings.businessProfile);
	obj.insert(u"quickReplies"_q, _settings.quickReplies);
	obj.insert(u"leadKeywords"_q, _settings.leadKeywords);

	QSaveFile file(SettingsFilePath());
	if (file.open(QIODevice::WriteOnly)) {
		file.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
		file.commit();
	}
}

void Storage::openDatabaseLocked() {
	const auto dbPath = DatabaseFilePath().toUtf8();
	if (sqlite3_open_v2(
			dbPath.constData(),
			&_db,
			SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
			nullptr) != SQLITE_OK) {
		if (_db) {
			sqlite3_close(_db);
			_db = nullptr;
		}
		return;
	}
	const char *kSchemaSql = R"SQL(
		PRAGMA journal_mode=WAL;
		PRAGMA synchronous=NORMAL;
		CREATE TABLE IF NOT EXISTS AiChatConfig (
			user_id INTEGER NOT NULL,
			peer_id INTEGER NOT NULL,
			incoming_enabled INTEGER NOT NULL DEFAULT 0,
			outgoing_enabled INTEGER NOT NULL DEFAULT 0,
			outgoing_lang TEXT NOT NULL DEFAULT '',
			auto_disabled INTEGER NOT NULL DEFAULT 0,
			PRIMARY KEY (user_id, peer_id)
		);
		CREATE TABLE IF NOT EXISTS AiTranslationCache (
			user_id INTEGER NOT NULL,
			peer_id INTEGER NOT NULL,
			message_id INTEGER NOT NULL,
			translation TEXT NOT NULL DEFAULT '',
			skipped INTEGER NOT NULL DEFAULT 0,
			updated_at INTEGER NOT NULL DEFAULT 0,
			PRIMARY KEY (user_id, peer_id, message_id)
		);
	)SQL";
	sqlite3_exec(_db, kSchemaSql, nullptr, nullptr, nullptr);
}

void Storage::loadChatConfigsLocked() {
	if (!_db) {
		return;
	}
	sqlite3_stmt *stmt = nullptr;
	const char *sql =
		"SELECT user_id, peer_id, incoming_enabled, outgoing_enabled, outgoing_lang, auto_disabled "
		"FROM AiChatConfig;";
	if (sqlite3_prepare_v2(_db, sql, -1, &stmt, nullptr) == SQLITE_OK) {
		while (sqlite3_step(stmt) == SQLITE_ROW) {
			ChatConfig cfg;
			cfg.userId = sqlite3_column_int64(stmt, 0);
			cfg.peerId = sqlite3_column_int64(stmt, 1);
			cfg.incomingEnabled = sqlite3_column_int(stmt, 2) != 0;
			cfg.outgoingEnabled = sqlite3_column_int(stmt, 3) != 0;
			if (const auto text = sqlite3_column_text(stmt, 4)) {
				cfg.outgoingLang = QString::fromUtf8(
					reinterpret_cast<const char*>(text));
			}
			cfg.autoDisabled = sqlite3_column_int(stmt, 5) != 0;
			_chatConfigs[{ cfg.userId, cfg.peerId }] = std::move(cfg);
		}
		sqlite3_finalize(stmt);
	}
}

void Storage::loadLeadsLocked() {
	_leads.clear();
	QFile file(LeadsFilePath());
	if (!file.exists() || !file.open(QIODevice::ReadOnly)) {
		return;
	}
	QJsonParseError err{};
	const auto doc = QJsonDocument::fromJson(file.readAll(), &err);
	if (err.error != QJsonParseError::NoError || !doc.isArray()) {
		return;
	}
	const auto arr = doc.array();
	for (const auto &v : arr) {
		if (!v.isObject()) {
			continue;
		}
		const auto o = v.toObject();
		LeadRecord rec;
		rec.session = o.value(u"session"_q).toVariant().toLongLong();
		rec.peer = o.value(u"peer"_q).toVariant().toLongLong();
		rec.msg = o.value(u"msg"_q).toVariant().toLongLong();
		rec.chat = o.value(u"chat"_q).toString();
		rec.from = o.value(u"from"_q).toString();
		rec.text = o.value(u"text"_q).toString();
		rec.keyword = o.value(u"keyword"_q).toString();
		rec.date = o.value(u"date"_q).toVariant().toLongLong();
		_leads.push_back(std::move(rec));
	}
}

void Storage::writeLeadsLocked() const {
	QDir().mkpath(DataDirPath());
	QJsonArray arr;
	for (const auto &rec : _leads) {
		QJsonObject o;
		o.insert(u"session"_q, rec.session);
		o.insert(u"peer"_q, rec.peer);
		o.insert(u"msg"_q, rec.msg);
		o.insert(u"chat"_q, rec.chat);
		o.insert(u"from"_q, rec.from);
		o.insert(u"text"_q, rec.text);
		o.insert(u"keyword"_q, rec.keyword);
		o.insert(u"date"_q, rec.date);
		arr.push_back(o);
	}
	QSaveFile file(LeadsFilePath());
	if (file.open(QIODevice::WriteOnly)) {
		file.write(QJsonDocument(arr).toJson(QJsonDocument::Indented));
		file.commit();
	}
}

SettingsData Storage::settings() const {
	std::lock_guard lock(_mutex);
	const_cast<Storage*>(this)->ensureInitializedLocked();
	return _settings;
}

void Storage::saveSettings(const SettingsData &data) {
	{
		std::lock_guard lock(_mutex);
		ensureInitializedLocked();
		_settings = data;
		writeSettingsLocked();
	}
	_settingsChanged.fire({});
}

rpl::producer<> Storage::settingsChanged() const {
	return _settingsChanged.events();
}

ChatConfig Storage::chatConfig(qint64 userId, qint64 peerId) {
	std::lock_guard lock(_mutex);
	ensureInitializedLocked();
	const auto it = _chatConfigs.find({ userId, peerId });
	if (it != _chatConfigs.end()) {
		return it->second;
	}
	ChatConfig def;
	def.userId = userId;
	def.peerId = peerId;
	return def;
}

void Storage::setChatConfig(const ChatConfig &config) {
	{
		std::lock_guard lock(_mutex);
		ensureInitializedLocked();
		_chatConfigs[{ config.userId, config.peerId }] = config;
		if (_db) {
			sqlite3_stmt *stmt = nullptr;
			const char *sql =
				"INSERT OR REPLACE INTO AiChatConfig "
				"(user_id, peer_id, incoming_enabled, outgoing_enabled, outgoing_lang, auto_disabled) "
				"VALUES (?, ?, ?, ?, ?, ?);";
			if (sqlite3_prepare_v2(_db, sql, -1, &stmt, nullptr) == SQLITE_OK) {
				const auto langUtf8 = config.outgoingLang.toUtf8();
				sqlite3_bind_int64(stmt, 1, config.userId);
				sqlite3_bind_int64(stmt, 2, config.peerId);
				sqlite3_bind_int(stmt, 3, config.incomingEnabled ? 1 : 0);
				sqlite3_bind_int(stmt, 4, config.outgoingEnabled ? 1 : 0);
				sqlite3_bind_text(
					stmt,
					5,
					langUtf8.constData(),
					langUtf8.size(),
					SQLITE_TRANSIENT);
				sqlite3_bind_int(stmt, 6, config.autoDisabled ? 1 : 0);
				sqlite3_step(stmt);
				sqlite3_finalize(stmt);
			}
		}
	}
	_chatConfigChanged.fire({ config.userId, config.peerId });
}

rpl::producer<std::pair<qint64, qint64>> Storage::chatConfigChanged() const {
	return _chatConfigChanged.events();
}

TranslationEntry Storage::getTranslation(
		qint64 userId,
		qint64 peerId,
		qint64 messageId) {
	std::lock_guard lock(_mutex);
	ensureInitializedLocked();
	const MsgKey key{ userId, peerId, messageId };
	if (const auto it = _translationCache.find(key); it != _translationCache.end()) {
		return it->second;
	}
	TranslationEntry entry;
	if (_db) {
		sqlite3_stmt *stmt = nullptr;
		const char *sql =
			"SELECT translation, skipped FROM AiTranslationCache "
			"WHERE user_id = ? AND peer_id = ? AND message_id = ? LIMIT 1;";
		if (sqlite3_prepare_v2(_db, sql, -1, &stmt, nullptr) == SQLITE_OK) {
			sqlite3_bind_int64(stmt, 1, userId);
			sqlite3_bind_int64(stmt, 2, peerId);
			sqlite3_bind_int64(stmt, 3, messageId);
			if (sqlite3_step(stmt) == SQLITE_ROW) {
				if (const auto text = sqlite3_column_text(stmt, 0)) {
					entry.text = QString::fromUtf8(
						reinterpret_cast<const char*>(text));
				}
				entry.skipped = sqlite3_column_int(stmt, 1) != 0;
				entry.found = true;
			}
			sqlite3_finalize(stmt);
		}
	}
	if (_translationCache.size() > kMaxMemoryCacheEntries) {
		_translationCache.clear();
	}
	_translationCache.emplace(key, entry);
	return entry;
}

void Storage::saveTranslation(
		qint64 userId,
		qint64 peerId,
		qint64 messageId,
		const QString &translation,
		bool skipped) {
	std::lock_guard lock(_mutex);
	ensureInitializedLocked();
	const MsgKey key{ userId, peerId, messageId };
	TranslationEntry entry;
	entry.text = translation;
	entry.skipped = skipped;
	entry.found = true;
	if (_translationCache.size() > kMaxMemoryCacheEntries) {
		_translationCache.clear();
	}
	_translationCache[key] = entry;

	if (_db) {
		sqlite3_stmt *stmt = nullptr;
		const char *sql =
			"INSERT OR REPLACE INTO AiTranslationCache "
			"(user_id, peer_id, message_id, translation, skipped, updated_at) "
			"VALUES (?, ?, ?, ?, ?, ?);";
		if (sqlite3_prepare_v2(_db, sql, -1, &stmt, nullptr) == SQLITE_OK) {
			const auto utf8 = translation.toUtf8();
			sqlite3_bind_int64(stmt, 1, userId);
			sqlite3_bind_int64(stmt, 2, peerId);
			sqlite3_bind_int64(stmt, 3, messageId);
			sqlite3_bind_text(
				stmt,
				4,
				utf8.constData(),
				utf8.size(),
				SQLITE_TRANSIENT);
			sqlite3_bind_int(stmt, 5, skipped ? 1 : 0);
			sqlite3_bind_int64(stmt, 6, static_cast<qint64>(base::unixtime::now()));
			sqlite3_step(stmt);
			sqlite3_finalize(stmt);
		}
	}
}

void Storage::removeTranslation(
		qint64 userId,
		qint64 peerId,
		qint64 messageId) {
	std::lock_guard lock(_mutex);
	ensureInitializedLocked();
	_translationCache.erase(MsgKey{ userId, peerId, messageId });
	if (_db) {
		sqlite3_stmt *stmt = nullptr;
		const char *sql =
			"DELETE FROM AiTranslationCache "
			"WHERE user_id = ? AND peer_id = ? AND message_id = ?;";
		if (sqlite3_prepare_v2(_db, sql, -1, &stmt, nullptr) == SQLITE_OK) {
			sqlite3_bind_int64(stmt, 1, userId);
			sqlite3_bind_int64(stmt, 2, peerId);
			sqlite3_bind_int64(stmt, 3, messageId);
			sqlite3_step(stmt);
			sqlite3_finalize(stmt);
		}
	}
}

std::vector<LeadRecord> Storage::leads() const {
	std::lock_guard lock(_mutex);
	const_cast<Storage*>(this)->ensureInitializedLocked();
	return _leads;
}

bool Storage::addLead(const LeadRecord &record) {
	bool added = false;
	{
		std::lock_guard lock(_mutex);
		ensureInitializedLocked();
		for (const auto &existing : _leads) {
			if (existing.session == record.session
				&& existing.peer == record.peer
				&& existing.msg == record.msg) {
				return false;
			}
		}
		_leads.insert(_leads.begin(), record);
		if (_leads.size() > kMaxLeadsCount) {
			_leads.resize(kMaxLeadsCount);
		}
		writeLeadsLocked();
		added = true;
	}
	if (added) {
		_leadsChanged.fire({});
	}
	return added;
}

void Storage::clearLeads() {
	{
		std::lock_guard lock(_mutex);
		ensureInitializedLocked();
		_leads.clear();
		writeLeadsLocked();
	}
	_leadsChanged.fire({});
}

rpl::producer<> Storage::leadsChanged() const {
	return _leadsChanged.events();
}

} // namespace Ayu::AiTranslate
