// NCTG AI Translate Runtime Manager
#include "ayu/features/ai_translate/ai_translate_manager.h"

#include "ayu/features/ai_translate/ai_translate_client.h"
#include "ayu/features/ai_translate/ai_translate_storage.h"
#include "ayu/ui/toasts.h"
#include "core/application.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/view/history_view_element.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "mainwindow.h"
#include "styles/style_widgets.h"
#include "ui/toast/toast.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include <QtCore/QDateTime>
#include <QtCore/QRegularExpression>
#include <QtWidgets/QApplication>

#include <algorithm>

namespace Ayu::AiTranslate {
namespace {

constexpr auto kBatchDebounceMs = 260;
constexpr auto kMaxBatchSize = 10;
constexpr auto kItemFailCooldownMs = 30 * 1000;
constexpr auto kErrorToastMinIntervalMs = 8 * 1000;

qint64 NowMs() {
	return QDateTime::currentMSecsSinceEpoch();
}

struct ProtectedPlaceholder {
	QString token;
	QString originalText;
	QString tagId;
};

struct ProtectedTextResult {
	QString maskedText;
	std::vector<ProtectedPlaceholder> placeholders;
};

ProtectedTextResult MaskTextWithTags(const TextWithTags &input) {
	ProtectedTextResult out;
	if (input.tags.isEmpty()) {
		out.maskedText = input.text;
		return out;
	}

	// Collect non-overlapping special tags (custom emoji / mention-name) to preserve intact
	struct Span {
		int offset = 0;
		int length = 0;
		QString id;
	};
	std::vector<Span> spans;
	for (const auto &tag : input.tags) {
		if (tag.offset < 0
			|| tag.length <= 0
			|| tag.offset + tag.length > input.text.size()) {
			continue;
		}
		if (tag.id.startsWith(u"custom-emoji"_q)
			|| tag.id.startsWith(u"mention-name"_q)
			|| tag.id.startsWith(u"emoji"_q)) {
			spans.push_back({ tag.offset, tag.length, tag.id });
		}
	}
	std::sort(spans.begin(), spans.end(), [](const Span &a, const Span &b) {
		return a.offset < b.offset;
	});

	QString result;
	int cursor = 0;
	int idx = 0;
	for (const auto &s : spans) {
		if (s.offset < cursor) {
			continue;
		}
		result += input.text.mid(cursor, s.offset - cursor);
		const auto token = u"⟦%1⟧"_q.arg(idx++);
		out.placeholders.push_back({
			token,
			input.text.mid(s.offset, s.length),
			s.id,
		});
		result += token;
		cursor = s.offset + s.length;
	}
	result += input.text.mid(cursor);
	out.maskedText = result;
	return out;
}

TextWithTags UnmaskTextWithTags(
		const QString &translated,
		const std::vector<ProtectedPlaceholder> &placeholders) {
	if (placeholders.empty()) {
		return { translated, {} };
	}
	static const QRegularExpression kTokenRx(u"⟦(\\d+)⟧"_q);
	TextWithTags out;
	int lastPos = 0;
	auto it = kTokenRx.globalMatch(translated);
	while (it.hasNext()) {
		const auto m = it.next();
		const auto idx = m.captured(1).toInt();
		if (idx < 0 || idx >= static_cast<int>(placeholders.size())) {
			continue;
		}
		out.text += translated.mid(lastPos, m.capturedStart() - lastPos);
		const auto startOffset = static_cast<int>(out.text.size());
		const auto &ph = placeholders[idx];
		out.text += ph.originalText;
		if (!ph.tagId.isEmpty()) {
			out.tags.push_back(TextWithTags::Tag{
				startOffset,
				static_cast<int>(ph.originalText.size()),
				ph.tagId,
			});
		}
		lastPos = m.capturedEnd();
	}
	out.text += translated.mid(lastPos);
	return out;
}

QString SenderDisplayName(not_null<const HistoryItem*> item) {
	if (item->out()) {
		return u"[Me] "_q;
	}
	const auto from = item->from();
	const auto name = from ? from->name() : item->history()->peer->name();
	return u"["_q + name + u"] "_q;
}

} // namespace

Manager &Manager::Instance() {
	static Manager instance;
	return instance;
}

Manager::Manager() {
	_batchTimer.setSingleShot(true);
	connect(&_batchTimer, &QTimer::timeout, this, [this] {
		flushIncomingBatches();
	});
}

void Manager::initialize() {
	Storage::Instance().initialize();
}

std::optional<QString> Manager::translationForDisplay(
		not_null<const HistoryItem*> item) const {
	if (item->isService() || !item->isRegular()) {
		return std::nullopt;
	}
	if (item->originalText().text.trimmed().isEmpty()) {
		return std::nullopt;
	}
	const auto userId = static_cast<qint64>(item->history()->session().userId().bare);
	const auto peerId = static_cast<qint64>(item->history()->peer->id.value);
	const auto msgId = static_cast<qint64>(item->id.bare);
	const auto entry = Storage::Instance().getTranslation(userId, peerId, msgId);
	if (entry.found && !entry.skipped && !entry.text.isEmpty()) {
		return entry.text;
	}
	return std::nullopt;
}

bool Manager::hasTranslation(not_null<const HistoryItem*> item) const {
	return translationForDisplay(item).has_value();
}

bool Manager::isTranslating(not_null<const HistoryItem*> item) const {
	const ItemKey key{
		static_cast<qint64>(item->history()->session().userId().bare),
		static_cast<qint64>(item->history()->peer->id.value),
		static_cast<qint64>(item->id.bare),
	};
	return _inFlightItems.contains(key);
}

Main::Session *Manager::findSession(qint64 userId) const {
	for (const auto &[index, account] : Core::App().domain().accounts()) {
		if (account && account->sessionExists()) {
			const auto session = &account->session();
			if (static_cast<qint64>(session->userId().bare) == userId) {
				return session;
			}
		}
	}
	return nullptr;
}

Window::SessionController *Manager::activeControllerFor(qint64 userId) const {
	if (const auto window = Core::App().activeWindow()) {
		if (const auto sc = window->sessionController()) {
			if (static_cast<qint64>(sc->session().userId().bare) == userId) {
				return sc;
			}
		}
	}
	if (const auto window = Core::App().activePrimaryWindow()) {
		if (const auto sc = window->sessionController()) {
			if (static_cast<qint64>(sc->session().userId().bare) == userId) {
				return sc;
			}
		}
	}
	return nullptr;
}

void Manager::handleLeadMatch(
		not_null<HistoryItem*> item,
		const QString &keyword,
		const QString &snippet) {
	const auto history = item->history();
	const auto peer = history->peer;
	const auto userId = static_cast<qint64>(history->session().userId().bare);
	const auto from = item->from();

	LeadRecord rec;
	rec.session = userId;
	rec.peer = static_cast<qint64>(peer->id.value);
	rec.msg = static_cast<qint64>(item->id.bare);
	rec.chat = peer->name();
	rec.from = from ? from->name() : peer->name();
	rec.text = snippet.left(200);
	rec.keyword = keyword;
	rec.date = static_cast<qint64>(item->date());

	if (!Storage::Instance().addLead(rec)) {
		return; // Already recorded
	}

	const auto preview = rec.text.simplified().left(80);
	const auto toastText = u"客户线索 · %1"_q.arg(keyword)
		+ u"\n%1：%2\n"_q.arg(rec.from, preview);

	const auto peerId = peer->id;
	const auto msgId = item->id;
	if (const auto controller = activeControllerFor(userId)) {
		auto cfg = ::Ui::Toast::Config{
			.text = TextWithEntities{ toastText },
			.st = &st::defaultToast,
			.adaptive = true,
			.duration = 7000,
		};
		Ayu::Ui::ShowToastWithAction(
			std::move(cfg),
			u"点击查看"_q,
			[=] {
				if (const auto sc = activeControllerFor(userId)) {
					sc->showPeerHistory(
						peerId,
						Window::SectionShow::Way::ClearStack,
						msgId);
				}
			});
		if (const auto w = controller->window().widget().get()) {
			QApplication::alert(w, 0);
		}
	}
}

void Manager::onIncomingMessage(not_null<HistoryItem*> item) {
	if (item->isService() || !item->isRegular() || item->out()) {
		return;
	}
	const auto text = item->originalText().text.trimmed();
	if (text.isEmpty()) {
		return;
	}

	const auto history = item->history();
	const auto peer = history->peer;
	const auto userId = static_cast<qint64>(history->session().userId().bare);
	const auto peerId = static_cast<qint64>(peer->id.value);
	const auto settings = Storage::Instance().settings();

	// 1. Lead keyword detection on original text (skip broadcast channels and bots)
	const auto isBot = peer->isUser() && peer->asUser()->isBot();
	if (!peer->isBroadcast() && !isBot && !settings.leadKeywords.trimmed().isEmpty()) {
		const auto kw = MatchLeadKeyword(text, settings.leadKeywords);
		if (!kw.isEmpty()) {
			handleLeadMatch(item, kw, text);
		}
	}

	// 2. Auto-enable bidirectional translation on first foreign private message
	auto chatCfg = Storage::Instance().chatConfig(userId, peerId);
	if (settings.autoPrivate
		&& settings.isConfigured()
		&& peer->isUser()
		&& !peer->isSelf()
		&& !isBot
		&& !chatCfg.autoDisabled
		&& !chatCfg.incomingEnabled
		&& IsClearlyForeign(text)) {
		chatCfg.incomingEnabled = true;
		chatCfg.outgoingEnabled = true;
		Storage::Instance().setChatConfig(chatCfg);

		if (const auto sc = activeControllerFor(userId)) {
			sc->showToast(
				u"「%1」用外语和你聊天，已自动开启双向翻译：收到的消息翻成中文，你打中文会翻成对方的语言再发。不需要的话在聊天右侧资料面板里关掉"_q
					.arg(peer->name()),
				7000);
		}
	}

	// 3. Auto-translate incoming if enabled for this chat
	if (chatCfg.incomingEnabled && settings.isConfigured()) {
		enqueueIncomingItem(item);
	}
}

void Manager::onItemDisplayed(not_null<HistoryItem*> item) {
	if (item->isService() || !item->isRegular() || item->out()) {
		return;
	}
	const auto &text = item->originalText().text;
	if (text.trimmed().isEmpty()) {
		return;
	}
	const auto userId = static_cast<qint64>(item->history()->session().userId().bare);
	const auto peerId = static_cast<qint64>(item->history()->peer->id.value);
	const auto chatCfg = Storage::Instance().chatConfig(userId, peerId);
	if (!chatCfg.incomingEnabled) {
		return;
	}
	if (!Storage::Instance().settings().isConfigured()) {
		return;
	}
	enqueueIncomingItem(item);
}

void Manager::onChatIncomingEnabled(not_null<History*> history) {
	if (!Storage::Instance().settings().isConfigured()) {
		return;
	}
	int count = 0;
	for (auto bIt = history->blocks.rbegin();
			bIt != history->blocks.rend() && count < 30;
			++bIt) {
		const auto &msgs = (*bIt)->messages;
		for (auto mIt = msgs.rbegin();
				mIt != msgs.rend() && count < 30;
				++mIt) {
			const auto item = (*mIt)->data();
			if (!item->out() && item->isRegular() && !item->isService()) {
				enqueueIncomingItem(item);
				++count;
			}
		}
	}
}

void Manager::enqueueIncomingItem(not_null<HistoryItem*> item) {
	const auto text = item->originalText().text.trimmed();
	if (text.isEmpty() || ShouldSkipIncomingTranslation(text)) {
		return;
	}
	const auto userId = static_cast<qint64>(item->history()->session().userId().bare);
	const auto peerId = static_cast<qint64>(item->history()->peer->id.value);
	const auto msgId = static_cast<qint64>(item->id.bare);

	const auto cached = Storage::Instance().getTranslation(userId, peerId, msgId);
	if (cached.found) {
		return;
	}

	const ItemKey itemKey{ userId, peerId, msgId };
	if (_inFlightItems.contains(itemKey)) {
		return;
	}
	const auto now = NowMs();
	if (const auto it = _failedCooldownUntilMs.find(itemKey);
			it != _failedCooldownUntilMs.end() && it->second > now) {
		return;
	}

	const ChatKey chatKey{ userId, peerId };
	auto &queue = _pendingByChat[chatKey];
	for (const auto &p : queue) {
		if (p.key == itemKey) {
			return;
		}
	}
	queue.push_back(PendingBatchItem{
		.key = itemKey,
		.peerId = item->history()->peer->id,
		.msgId = item->id,
		.text = text,
	});
	scheduleBatchFlush();
}

void Manager::scheduleBatchFlush() {
	if (_batchTimer.isActive()) {
		return;
	}
	const auto now = NowMs();
	const auto waitMs = (_globalCooldownUntilMs > now)
		? static_cast<int>(std::min<qint64>(_globalCooldownUntilMs - now, 60000))
		: kBatchDebounceMs;
	_batchTimer.start(std::max(50, waitMs));
}

void Manager::flushIncomingBatches() {
	if (NowMs() < _globalCooldownUntilMs) {
		scheduleBatchFlush();
		return;
	}
	std::vector<ChatKey> ready;
	for (const auto &[chatKey, queue] : _pendingByChat) {
		if (!queue.empty() && !_activeBatchChats.contains(chatKey)) {
			ready.push_back(chatKey);
		}
	}
	for (const auto &chatKey : ready) {
		dispatchChatBatch(chatKey);
	}
}

void Manager::dispatchChatBatch(const ChatKey &chatKey) {
	auto qIt = _pendingByChat.find(chatKey);
	if (qIt == _pendingByChat.end() || qIt->second.empty()) {
		return;
	}
	if (_activeBatchChats.contains(chatKey)) {
		return;
	}

	auto &queue = qIt->second;
	std::vector<PendingBatchItem> batch;
	batch.reserve(kMaxBatchSize);
	while (!queue.empty() && static_cast<int>(batch.size()) < kMaxBatchSize) {
		auto next = std::move(queue.front());
		queue.pop_front();
		if (Storage::Instance().getTranslation(
				next.key.userId,
				next.key.peerId,
				next.key.msgId).found) {
			continue;
		}
		if (_inFlightItems.contains(next.key)) {
			continue;
		}
		_inFlightItems.insert(next.key);
		batch.push_back(std::move(next));
	}
	if (batch.empty()) {
		return;
	}

	_activeBatchChats.insert(chatKey);

	std::vector<QString> contextLines;
	const auto cfg = Storage::Instance().settings();
	if (cfg.contextSize > 0) {
		if (const auto session = findSession(chatKey.userId)) {
			const auto history = session->data().history(batch.front().peerId);
			contextLines = collectRecentContext(
				history,
				batch.front().msgId,
				cfg.contextSize);
		}
	}

	std::vector<Client::BatchItem> reqItems;
	reqItems.reserve(batch.size());
	for (const auto &b : batch) {
		reqItems.push_back({ QString::number(b.key.msgId), b.text });
	}

	Client::Instance().translateIncomingBatch(
		reqItems,
		contextLines,
		[this, chatKey, batch = std::move(batch)](Client::BatchResult res) {
			_activeBatchChats.erase(chatKey);
			for (const auto &b : batch) {
				_inFlightItems.erase(b.key);
			}

			const auto now = NowMs();
			if (!res.error.isEmpty()) {
				if (res.httpStatus == 429) {
					const auto backoffSec = (res.retryAfterSeconds > 0)
						? res.retryAfterSeconds
						: 15;
					_globalCooldownUntilMs = now + backoffSec * 1000LL;
					// Re-queue items for automatic retry
					auto &q = _pendingByChat[chatKey];
					for (auto it = batch.rbegin(); it != batch.rend(); ++it) {
						q.push_front(*it);
					}
				} else {
					for (const auto &b : batch) {
						_failedCooldownUntilMs[b.key] = now + kItemFailCooldownMs;
					}
				}

				if (now - _lastErrorToastMs >= kErrorToastMinIntervalMs) {
					_lastErrorToastMs = now;
					if (const auto sc = activeControllerFor(chatKey.userId)) {
						QString suffix;
						if (res.httpStatus == 401 || res.httpStatus == 403 || res.httpStatus == 404) {
							suffix = u"，请检查 AI 翻译设置"_q;
						} else if (res.httpStatus == 429) {
							suffix = u"，稍后会自动重试"_q;
						} else {
							suffix = u"，可以右键消息选「AI 翻译」再试"_q;
						}
						sc->showToast(
							u"AI 翻译失败：%1"_q.arg(res.error) + suffix,
							5000);
					}
				}
			} else {
				const auto session = findSession(chatKey.userId);
				const auto settings = Storage::Instance().settings();
				for (const auto &b : batch) {
					const auto kStr = QString::number(b.key.msgId);
					const auto tIt = res.translations.find(kStr);
					if (tIt == res.translations.end()) {
						continue;
					}
					if (tIt->second.has_value() && !tIt->second->isEmpty()) {
						Storage::Instance().saveTranslation(
							b.key.userId,
							b.key.peerId,
							b.key.msgId,
							*tIt->second,
							false);
						if (session) {
							if (const auto item = session->data().message(
									b.peerId,
									b.msgId)) {
								session->data().requestItemTextRefresh(item);
								// Also check Chinese lead keywords on translated text
								const auto peer = item->history()->peer;
								const auto isBot = peer->isUser() && peer->asUser()->isBot();
								if (!peer->isBroadcast()
									&& !isBot
									&& !settings.leadKeywords.trimmed().isEmpty()) {
									const auto kw = MatchLeadKeyword(
										*tIt->second,
										settings.leadKeywords);
									if (!kw.isEmpty()) {
										handleLeadMatch(item, kw, *tIt->second);
									}
								}
							}
						}
					} else {
						Storage::Instance().saveTranslation(
							b.key.userId,
							b.key.peerId,
							b.key.msgId,
							QString(),
							true);
					}
				}
			}

			if (!_pendingByChat[chatKey].empty()) {
				scheduleBatchFlush();
			}
		});
}

void Manager::translateSingleMessage(
		not_null<HistoryItem*> item,
		bool forceRetranslate,
		Window::SessionController *controller) {
	if (item->isService() || !item->isRegular()) {
		return;
	}
	const auto text = item->originalText().text.trimmed();
	if (text.isEmpty()) {
		return;
	}
	const auto userId = static_cast<qint64>(item->history()->session().userId().bare);
	const auto peerId = item->history()->peer->id;
	const auto msgId = item->id;
	const auto sc = controller ? controller : activeControllerFor(userId);

	const auto settings = Storage::Instance().settings();
	if (!settings.isConfigured()) {
		if (sc) {
			sc->showToast(
				u"请先在「设置 → NCTG 偏好设置 → AI 翻译」中填写接口地址、密钥和模型名"_q,
				5000);
		}
		return;
	}

	const ItemKey key{ userId, static_cast<qint64>(peerId.value), static_cast<qint64>(msgId.bare) };
	if (_inFlightItems.contains(key)) {
		return;
	}

	if (forceRetranslate) {
		Storage::Instance().removeTranslation(key.userId, key.peerId, key.msgId);
	}
	_inFlightItems.insert(key);
	if (sc) {
		sc->showToast(
			forceRetranslate ? u"正在重新翻译这条消息…"_q : u"正在翻译这条消息…"_q,
			2500);
	}

	const auto contextLines = (settings.contextSize > 0)
		? collectRecentContext(item->history(), msgId, settings.contextSize)
		: std::vector<QString>{};
	const auto kStr = QString::number(key.msgId);
	Client::Instance().translateIncomingBatch(
		{ { kStr, text } },
		contextLines,
		[this, key, peerId, msgId, kStr](Client::BatchResult res) {
			_inFlightItems.erase(key);
			const auto session = findSession(key.userId);
			const auto scNow = activeControllerFor(key.userId);
			if (!res.error.isEmpty()) {
				if (scNow) {
					scNow->showToast(u"翻译失败：%1"_q.arg(res.error), 5000);
				}
				return;
			}
			const auto it = res.translations.find(kStr);
			if (it != res.translations.end()
				&& it->second.has_value()
				&& !it->second->isEmpty()) {
				Storage::Instance().saveTranslation(
					key.userId,
					key.peerId,
					key.msgId,
					*it->second,
					false);
				if (session) {
					if (const auto refreshed = session->data().message(peerId, msgId)) {
						session->data().requestItemTextRefresh(refreshed);
					}
				}
			} else {
				Storage::Instance().saveTranslation(
					key.userId,
					key.peerId,
					key.msgId,
					QString(),
					true);
				if (scNow) {
					scNow->showToast(u"模型认为这条消息不需要翻译"_q, 3500);
				}
			}
		});
}

bool Manager::shouldTranslateOutgoing(
		not_null<History*> history,
		const QString &text) const {
	if (text.trimmed().isEmpty()) {
		return false;
	}
	if (StripLinksAndMentions(text).isEmpty()) {
		return false;
	}
	const auto userId = static_cast<qint64>(history->session().userId().bare);
	const auto peerId = static_cast<qint64>(history->peer->id.value);
	return Storage::Instance().chatConfig(userId, peerId).outgoingEnabled;
}

void Manager::translateOutgoingMessage(
		not_null<History*> history,
		TextWithTags original,
		FullMsgId replyToMsgId,
		Window::SessionController *controller,
		Fn<void(TextWithTags translated)> onSuccess,
		Fn<void(QString error)> onFail) {
	const auto userId = static_cast<qint64>(history->session().userId().bare);
	const auto peerId = history->peer->id;
	const auto sc = controller ? controller : activeControllerFor(userId);

	if (!Storage::Instance().settings().isConfigured()) {
		const auto err = u"请先在「设置 → NCTG 偏好设置 → AI 翻译」中填写接口地址、密钥和模型名"_q;
		if (onFail) onFail(err);
		return;
	}

	const ChatKey chatKey{ userId, static_cast<qint64>(peerId.value) };
	auto &queue = _outgoingQueues[chatKey];
	const auto ahead = static_cast<int>(queue.size())
		+ (_activeOutgoingChats.contains(chatKey) ? 1 : 0);
	if (sc) {
		if (ahead > 0) {
			sc->showToast(
				u"前面还有 %1 条在翻译，翻译好后按顺序发送"_q.arg(ahead),
				3000);
		} else {
			sc->showToast(u"正在翻译…"_q, 2000);
		}
	}

	queue.push_back(OutgoingJob{
		.userId = userId,
		.peerId = peerId,
		.original = std::move(original),
		.replyToMsgId = replyToMsgId,
		.onSuccess = std::move(onSuccess),
		.onFail = std::move(onFail),
	});
	if (!_activeOutgoingChats.contains(chatKey)) {
		startNextOutgoing(chatKey);
	}
}

void Manager::startNextOutgoing(const ChatKey &chatKey) {
	auto qIt = _outgoingQueues.find(chatKey);
	if (qIt == _outgoingQueues.end() || qIt->second.empty()) {
		_activeOutgoingChats.erase(chatKey);
		return;
	}
	_activeOutgoingChats.insert(chatKey);
	auto job = std::make_shared<OutgoingJob>(std::move(qIt->second.front()));
	qIt->second.pop_front();

	const auto session = findSession(job->userId);
	if (!session) {
		if (job->onFail) job->onFail(u"会话已结束"_q);
		_activeOutgoingChats.erase(chatKey);
		startNextOutgoing(chatKey);
		return;
	}

	const auto history = session->data().history(job->peerId);
	const auto chatCfg = Storage::Instance().chatConfig(
		job->userId,
		static_cast<qint64>(job->peerId.value));
	const auto settings = Storage::Instance().settings();

	HistoryItem *replyItem = nullptr;
	if (job->replyToMsgId) {
		replyItem = session->data().message(job->replyToMsgId);
	}
	QString referenceMsg;
	const auto contextLines = collectRecentContext(
		history,
		MsgId(0),
		std::max(settings.contextSize, 6),
		&referenceMsg,
		replyItem);

	const auto masked = std::make_shared<ProtectedTextResult>(
		MaskTextWithTags(job->original));

	Client::Instance().translateOutgoing(
		masked->maskedText,
		chatCfg.outgoingLang,
		referenceMsg,
		contextLines,
		[this, chatKey, job, masked](QString translated, QString error) {
			if (!error.isEmpty()) {
				if (job->onFail) {
					job->onFail(error);
				}
			} else {
				auto restored = UnmaskTextWithTags(
					translated,
					masked->placeholders);
				if (job->onSuccess) {
					job->onSuccess(std::move(restored));
				}
			}
			_activeOutgoingChats.erase(chatKey);
			startNextOutgoing(chatKey);
		});
}

void Manager::translateOutgoingPlainText(
		not_null<History*> history,
		const QString &text,
		Fn<void(QString translated, QString error)> done) {
	const auto userId = static_cast<qint64>(history->session().userId().bare);
	const auto peerId = static_cast<qint64>(history->peer->id.value);
	const auto chatCfg = Storage::Instance().chatConfig(userId, peerId);
	const auto settings = Storage::Instance().settings();

	QString referenceMsg;
	const auto contextLines = collectRecentContext(
		history,
		MsgId(0),
		std::max(settings.contextSize, 6),
		&referenceMsg);

	Client::Instance().translateOutgoing(
		text,
		chatCfg.outgoingLang,
		referenceMsg,
		contextLines,
		std::move(done));
}

std::vector<QString> Manager::collectRecentContext(
		not_null<History*> history,
		MsgId beforeMsgId,
		int limit,
		QString *outReferenceMessage,
		HistoryItem *explicitReference) const {
	std::vector<QString> collected;
	if (explicitReference) {
		const auto refText = explicitReference->originalText().text.trimmed();
		if (!refText.isEmpty() && outReferenceMessage) {
			*outReferenceMessage = refText;
		}
	}

	QString foundRef;
	const auto wantLines = std::max(limit, 0);
	const auto needRef = (outReferenceMessage && outReferenceMessage->isEmpty());

	for (auto bIt = history->blocks.rbegin();
			bIt != history->blocks.rend();
			++bIt) {
		const auto &msgs = (*bIt)->messages;
		for (auto mIt = msgs.rbegin(); mIt != msgs.rend(); ++mIt) {
			const auto item = (*mIt)->data();
			if (!item->isRegular() || item->isService()) {
				continue;
			}
			if (beforeMsgId && item->id >= beforeMsgId) {
				continue;
			}
			const auto text = item->originalText().text.trimmed();
			if (text.isEmpty()) {
				continue;
			}
			if (needRef && foundRef.isEmpty() && !item->out()) {
				foundRef = text;
			}
			if (static_cast<int>(collected.size()) < wantLines) {
				collected.push_back(SenderDisplayName(item) + text.left(300));
			}
			if (static_cast<int>(collected.size()) >= wantLines
				&& (!needRef || !foundRef.isEmpty())) {
				break;
			}
		}
		if (static_cast<int>(collected.size()) >= wantLines
			&& (!needRef || !foundRef.isEmpty())) {
			break;
		}
	}

	if (needRef && !foundRef.isEmpty()) {
		*outReferenceMessage = foundRef;
	}
	std::reverse(collected.begin(), collected.end());
	return collected;
}

} // namespace Ayu::AiTranslate
