// NCTG AI Translate Settings, Profile Controls, and Sales Assistant Dialogs
#pragma once

#include "base/object_ptr.h"
#include "settings/settings_common.h"
#include "settings/settings_common_session.h"

class HistoryItem;
class PeerData;

namespace Main {
class Session;
} // namespace Main

namespace Ui {
class PopupMenu;
class RpWidget;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace Settings {

class AyuAiTranslate : public Section<AyuAiTranslate> {
public:
	AyuAiTranslate(
		QWidget *parent,
		not_null<Window::SessionController*> controller);

	[[nodiscard]] rpl::producer<QString> title() override;

private:
	void setupContent();
};

[[nodiscard]] Type AyuAiTranslateId();

} // namespace Settings

namespace Ayu::AiTranslate {

[[nodiscard]] object_ptr<Ui::RpWidget> CreateProfileSection(
	not_null<Window::SessionController*> controller,
	not_null<Ui::RpWidget*> parent,
	not_null<PeerData*> peer);

void InsertTextIntoChatInput(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer,
	const QString &text);

void ShowAiReplyBox(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer,
	HistoryItem *targetItem = nullptr);

void FillQuickRepliesSubmenu(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer,
	not_null<Ui::PopupMenu*> menu);

void ShowAiSummaryBox(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer);

void ShowAiLeadsBox(not_null<Window::SessionController*> controller);

[[nodiscard]] int CountPendingCustomers(not_null<Main::Session*> session);
void ShowPendingCustomersBox(not_null<Window::SessionController*> controller);

void CreateStandardChatFolders(not_null<Window::SessionController*> controller);

} // namespace Ayu::AiTranslate
