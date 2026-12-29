// NCTG AI Translate Runtime Manager
#pragma once

#include "data/data_msg_id.h"
#include "ui/text/text_entity.h"

#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QTimer>

#include <deque>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

class History;
class HistoryItem;
class PeerData;

namespace Main {
class Session;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace Ayu::AiTranslate {

class Manager final : public QObject {
public:
	static Manager &Instance();

	void initialize();

	[[nodiscard]] std::optional<QString> translationForDisplay(
		not_null<const HistoryItem*> item) const;
	[[nodiscard]] bool hasTranslation(
		not_null<const HistoryItem*> item) const;
	[[nodiscard]] bool isTranslating(
		not_null<const HistoryItem*> item) const;

	void onIncomingMessage(not_null<HistoryItem*> item);
	void onItemDisplayed(not_null<HistoryItem*> item);
	void onChatIncomingEnabled(not_null<History*> history);

	void translateSingleMessage(
		not_null<HistoryItem*> item,
		bool forceRetranslate,
		Window::SessionController *controller = nullptr);

	[[nodiscard]] bool shouldTranslateOutgoing(
		not_null<History*> history,
		const QString &text) const;

	void translateOutgoingMessage(
		not_null<History*> history,
		TextWithTags original,
		FullMsgId replyToMsgId,
		Window::SessionController *controller,
		Fn<void(TextWithTags translated)> onSuccess,
		Fn<void(QString error)> onFail);

	void translateOutgoingPlainText(
		not_null<History*> history,
		const QString &text,
		Fn<void(QString translated, QString error)> done);

	[[nodiscard]] std::vector<QString> collectRecentContext(
		not_null<History*> history,
		MsgId beforeMsgId,
		int limit,
		QString *outReferenceMessage = nullptr,
		HistoryItem *explicitReference = nullptr) const;

private:
	Manager();

	struct ChatKey {
		qint64 userId = 0;
		qint64 peerId = 0;
		auto operator<=>(const ChatKey &) const = default;
	};

	struct ItemKey {
		qint64 userId = 0;
		qint64 peerId = 0;
		qint64 msgId = 0;
		auto operator<=>(const ItemKey &) const = default;
	};

	struct PendingBatchItem {
		ItemKey key;
		PeerId peerId;
		MsgId msgId;
		QString text;
	};

	struct OutgoingJob {
		qint64 userId = 0;
		PeerId peerId;
		TextWithTags original;
		FullMsgId replyToMsgId;
		Fn<void(TextWithTags translated)> onSuccess;
		Fn<void(QString error)> onFail;
	};

	void enqueueIncomingItem(not_null<HistoryItem*> item);
	void scheduleBatchFlush();
	void flushIncomingBatches();
	void dispatchChatBatch(const ChatKey &chatKey);
	void startNextOutgoing(const ChatKey &chatKey);

	void handleLeadMatch(
		not_null<HistoryItem*> item,
		const QString &keyword,
		const QString &snippet);

	[[nodiscard]] Main::Session *findSession(qint64 userId) const;
	[[nodiscard]] Window::SessionController *activeControllerFor(
		qint64 userId) const;

	QTimer _batchTimer;
	std::map<ChatKey, std::deque<PendingBatchItem>> _pendingByChat;
	std::set<ChatKey> _activeBatchChats;
	std::set<ItemKey> _inFlightItems;
	std::map<ItemKey, qint64> _failedCooldownUntilMs;

	std::map<ChatKey, std::deque<OutgoingJob>> _outgoingQueues;
	std::set<ChatKey> _activeOutgoingChats;

	qint64 _globalCooldownUntilMs = 0;
	qint64 _lastErrorToastMs = 0;
};

} // namespace Ayu::AiTranslate
