// NCTG AI Translate Settings, Profile Controls, and Sales Assistant Dialogs
#include "ayu/features/ai_translate/ai_translate_ui.h"

#include "apiwrap.h"
#include "ayu/features/ai_translate/ai_translate_client.h"
#include "ayu/features/ai_translate/ai_translate_manager.h"
#include "ayu/features/ai_translate/ai_translate_storage.h"
#include "ayu/ui/settings/ayu_builder.h"
#include "ayu/ui/settings/settings_main.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "data/data_chat_filters.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "dialogs/dialogs_main_list.h"
#include "dialogs/dialogs_row.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang_auto.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "settings/settings_builder.h"
#include "settings/settings_common.h"
#include "styles/style_boxes.h"
#include "styles/style_info.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"
#include "ui/boxes/single_choice_box.h"
#include "ui/layers/generic_box.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include <QtCore/QDateTime>
#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>

#include <algorithm>

namespace Ayu::AiTranslate {
namespace {

QString PreviewValue(const QString &value, const QString &emptyLabel) {
	const auto trimmed = value.trimmed().simplified();
	if (trimmed.isEmpty()) {
		return emptyLabel;
	}
	return (trimmed.size() > 24) ? (trimmed.left(23) + u"…"_q) : trimmed;
}

QString ReasoningLabel(const QString &effort) {
	if (effort == u"minimal"_q) {
		return u"最快（minimal）"_q;
	} else if (effort == u"low"_q) {
		return u"快（low，推荐）"_q;
	} else if (effort == u"medium"_q) {
		return u"中等（medium）"_q;
	}
	return u"不设置（模型默认，最慢）"_q;
}

QString ContextSizeLabel(int count) {
	return (count <= 0) ? u"不参考"_q : u"最近 %1 条"_q.arg(count);
}

void ShowTextInputBox(
		not_null<Window::SessionController*> controller,
		const QString &title,
		const QString &placeholder,
		const QString &initialValue,
		bool multiLine,
		const QString &description,
		Fn<void(QString)> onSave) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(title));
		box->setWidth(st::boxWideWidth);

		const auto field = box->addRow(
			object_ptr<Ui::InputField>(
				box,
				st::defaultInputField,
				multiLine
					? Ui::InputField::Mode::MultiLine
					: Ui::InputField::Mode::SingleLine,
				rpl::single(placeholder)),
			st::boxRowPadding);
		field->setText(initialValue);
		if (multiLine) {
			field->setMaxHeight(st::boxWideWidth / 2);
		}
		box->setFocusCallback([=] {
			field->setFocusFast();
		});

		if (!description.isEmpty()) {
			Ui::AddSkip(box->verticalLayout());
			box->addRow(
				object_ptr<Ui::FlatLabel>(
					box,
					rpl::single(description),
					st::boxDividerLabel),
				st::boxRowPadding);
		}

		const auto submit = [=] {
			const auto val = field->getLastText();
			box->closeBox();
			if (onSave) {
				onSave(val);
			}
		};
		if (!multiLine) {
			field->submits() | rpl::on_next(submit, field->lifetime());
		}
		box->addButton(tr::lng_settings_save(), submit);
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	}));
}

void ShowApiKeyBox(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"API 密钥"_q));
		box->setWidth(st::boxWideWidth);

		const auto field = box->addRow(
			object_ptr<Ui::InputField>(
				box,
				st::defaultInputField,
				Ui::InputField::Mode::SingleLine,
				rpl::single(u"粘贴新的密钥，例如 sk-..."_q)),
			st::boxRowPadding);
		box->setFocusCallback([=] {
			field->setFocusFast();
		});

		Ui::AddSkip(box->verticalLayout());
		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(u"出于安全考虑不显示已保存的密钥；留空并保存会保持原密钥不变，要删掉密钥请点「清除密钥」。密钥用 Windows 账户加密后保存在本机。"_q),
				st::boxDividerLabel),
			st::boxRowPadding);

		const auto save = [=] {
			const auto entered = field->getLastText().trimmed();
			if (!entered.isEmpty()) {
				auto cfg = Storage::Instance().settings();
				cfg.apiKey = entered;
				Storage::Instance().saveSettings(cfg);
			}
			box->closeBox();
		};
		field->submits() | rpl::on_next(save, field->lifetime());

		box->addLeftButton(rpl::single(u"清除密钥"_q), [=] {
			auto cfg = Storage::Instance().settings();
			cfg.apiKey.clear();
			Storage::Instance().saveSettings(cfg);
			box->closeBox();
		});
		box->addButton(tr::lng_settings_save(), save);
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	}));
}

void ShowManualModelBox(not_null<Window::SessionController*> controller) {
	const auto current = Storage::Instance().settings().model;
	ShowTextInputBox(
		controller,
		u"模型名称"_q,
		u"例如 gpt-4o-mini、deepseek-chat、claude-sonnet-4-5"_q,
		current,
		false,
		QString(),
		[](QString val) {
			const auto trimmed = val.trimmed();
			if (!trimmed.isEmpty()) {
				auto cfg = Storage::Instance().settings();
				cfg.model = trimmed;
				Storage::Instance().saveSettings(cfg);
			}
		});
}

void ShowModelPickerBox(
		not_null<Window::SessionController*> controller,
		const QStringList &models) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"选择模型（共 %1 个）"_q.arg(models.size())));
		box->setWidth(st::boxWideWidth);

		const auto searchField = box->addRow(
			object_ptr<Ui::InputField>(
				box,
				st::defaultInputField,
				Ui::InputField::Mode::SingleLine,
				rpl::single(u"搜索模型，例如 gpt、claude、deepseek"_q)),
			st::boxRowPadding);
		box->setFocusCallback([=] {
			searchField->setFocusFast();
		});

		Ui::AddSkip(box->verticalLayout());
		const auto listWrap = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			style::margins());

		const auto currentModel = Storage::Instance().settings().model;
		const auto rebuild = [=](const QString &query) {
			listWrap->clear();
			const auto q = query.trimmed();
			int shown = 0;
			for (const auto &m : models) {
				if (!q.isEmpty() && !m.contains(q, Qt::CaseInsensitive)) {
					continue;
				}
				const auto label = (m == currentModel)
					? (u"✓ "_q + m)
					: m;
				const auto btn = listWrap->add(
					object_ptr<Ui::SettingsButton>(
						listWrap,
						rpl::single(label),
						st::settingsButtonNoIcon));
				btn->setClickedCallback([=] {
					auto cfg = Storage::Instance().settings();
					cfg.model = m;
					Storage::Instance().saveSettings(cfg);
					box->closeBox();
				});
				if (++shown >= 120) {
					break;
				}
			}
			listWrap->resizeToWidth(box->width());
		};

		rebuild(QString());
		searchField->changes() | rpl::on_next([=] {
			rebuild(searchField->getLastText());
		}, searchField->lifetime());

		box->addLeftButton(rpl::single(u"手动输入"_q), [=] {
			box->closeBox();
			ShowManualModelBox(controller);
		});
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	}));
}

QString FormatPeerDisplayName(not_null<Main::Session*> session, PeerId peerId) {
	if (const auto peer = session->data().peerLoaded(peerId)) {
		const auto name = peer->name();
		const auto uname = peer->username();
		return uname.isEmpty() ? name : (name + u" (@"_q + uname + u")"_q);
	}
	return u"未知"_q;
}

} // namespace

void InsertTextIntoChatInput(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer,
		const QString &text) {
	if (text.isEmpty()) {
		return;
	}
	controller->content()->insertAiTextForPeer(peer, text);
}

object_ptr<Ui::RpWidget> CreateProfileSection(
		not_null<Window::SessionController*> controller,
		not_null<Ui::RpWidget*> parent,
		not_null<PeerData*> peer) {
	auto result = object_ptr<Ui::VerticalLayout>(parent);
	const auto container = result.data();

	const auto userId = static_cast<qint64>(peer->session().userId().bare);
	const auto peerId = static_cast<qint64>(peer->id.value);

	Ui::AddSkip(container);
	Ui::AddSubsectionTitle(container, rpl::single(u"AI 翻译"_q));

	auto cfgStream = rpl::single(std::pair{ userId, peerId })
		| rpl::then(
			Storage::Instance().chatConfigChanged()
			| rpl::filter([=](std::pair<qint64, qint64> changed) {
				return changed.first == userId && changed.second == peerId;
			}))
		| rpl::map([=](std::pair<qint64, qint64>) {
			return Storage::Instance().chatConfig(userId, peerId);
		});

	const auto incomingBtn = Settings::AddButtonWithIcon(
		container,
		rpl::single(u"自动翻译收到的消息"_q),
		st::settingsButton,
		{ &st::menuIconTranslate });
	incomingBtn->toggleOn(
		rpl::duplicate(cfgStream)
		| rpl::map([](const ChatConfig &c) { return c.incomingEnabled; }));
	incomingBtn->toggledChanges() | rpl::on_next([=](bool enabled) {
		auto cfg = Storage::Instance().chatConfig(userId, peerId);
		if (cfg.incomingEnabled == enabled) {
			return;
		}
		cfg.incomingEnabled = enabled;
		cfg.autoDisabled = !enabled;
		Storage::Instance().setChatConfig(cfg);
		if (enabled) {
			Manager::Instance().onChatIncomingEnabled(peer->owner().history(peer));
		}
	}, incomingBtn->lifetime());

	const auto outgoingBtn = Settings::AddButtonWithIcon(
		container,
		rpl::single(u"发送时自动翻译"_q),
		st::settingsButton,
		{ &st::menuIconForward });
	outgoingBtn->toggleOn(
		rpl::duplicate(cfgStream)
		| rpl::map([](const ChatConfig &c) { return c.outgoingEnabled; }));
	outgoingBtn->toggledChanges() | rpl::on_next([=](bool enabled) {
		auto cfg = Storage::Instance().chatConfig(userId, peerId);
		if (cfg.outgoingEnabled == enabled) {
			return;
		}
		cfg.outgoingEnabled = enabled;
		Storage::Instance().setChatConfig(cfg);
	}, outgoingBtn->lifetime());

	const auto langBtn = Settings::AddButtonWithLabel(
		container,
		rpl::single(u"对方看到的语言"_q),
		rpl::duplicate(cfgStream)
			| rpl::map([](const ChatConfig &c) {
				return LanguageLabel(c.outgoingLang);
			}),
		st::settingsButtonNoIcon);
	langBtn->setClickedCallback([=] {
		const auto &langs = SupportedLanguages();
		std::vector<QString> labels;
		labels.reserve(langs.size() + 1);
		labels.push_back(u"自动识别（根据对方的消息判断）"_q);
		const auto currentCode = Storage::Instance()
			.chatConfig(userId, peerId)
			.outgoingLang;
		int initialIndex = 0;
		for (int i = 0; i < static_cast<int>(langs.size()); ++i) {
			labels.push_back(langs[i].label);
			if (langs[i].code == currentCode) {
				initialIndex = i + 1;
			}
		}
		controller->show(Box([=](not_null<Ui::GenericBox*> box) {
			SingleChoiceBox(box, {
				.title = rpl::single(u"对方看到的语言"_q),
				.options = labels,
				.initialSelection = initialIndex,
				.callback = [=](int index) {
					auto cfg = Storage::Instance().chatConfig(userId, peerId);
					cfg.outgoingLang = (index <= 0)
						? QString()
						: langs[index - 1].code;
					Storage::Instance().setChatConfig(cfg);
				},
			});
		}));
	});

	Ui::AddSkip(container);
	Ui::AddDividerText(
		container,
		rpl::single(u"收到的外语消息会翻译成中文，显示在原文下方；中文消息不翻译。开启发送翻译后，你输入中文，点发送时会自动翻译成对方的语言再发出。"_q));

	return result;
}

void ShowAiReplyBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer,
		HistoryItem *targetItem) {
	const auto settings = Storage::Instance().settings();
	if (!settings.isConfigured()) {
		controller->showToast(u"请先在设置 → NCTG → AI 翻译里配置模型"_q, 5000);
		return;
	}

	const auto history = peer->owner().history(peer);
	QString referenceMsg;
	auto contextLines = Manager::Instance().collectRecentContext(
		history,
		MsgId(0),
		std::max(settings.contextSize, 10),
		&referenceMsg,
		targetItem);

	if (referenceMsg.trimmed().isEmpty()) {
		if (const auto last = history->lastMessage()) {
			referenceMsg = last->originalText().text.trimmed();
		}
	}
	if (referenceMsg.trimmed().isEmpty()) {
		controller->showToast(u"没有可参考的客户文字消息"_q, 3500);
		return;
	}

	const auto chatTitle = peer->name();
	const auto hasProfile = !settings.businessProfile.trimmed().isEmpty();

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"AI 帮我回复"_q));
		box->setWidth(st::boxWideWidth);

		struct State {
			QString currentDraft;
			Ui::FlatLabel *label = nullptr;
			bool loading = false;
		};
		const auto state = box->lifetime().make_state<State>();
		state->label = box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(hasProfile
					? u"正在生成…"_q
					: u"正在生成…\n\n提示：在 设置 → NCTG → AI 翻译 → 业务资料 里写上你卖什么、价格和规则，回复会准确很多。"_q),
				st::boxLabel),
			st::boxRowPadding);
		state->label->setSelectable(true);

		const auto weakBox = base::make_weak(box.get());
		const auto runGenerate = std::make_shared<Fn<void(QString)>>();
		*runGenerate = [=](QString previousDraft) {
			if (state->loading) {
				return;
			}
			state->loading = true;
			state->label->setText(u"正在生成…"_q);
			Client::Instance().generateSalesReply(
				chatTitle,
				referenceMsg,
				contextLines,
				previousDraft,
				[=](Client::SalesReplyResult res) {
					if (!weakBox) {
						return;
					}
					state->loading = false;
					if (!res.error.isEmpty()) {
						state->label->setText(u"生成失败：%1"_q.arg(res.error));
						return;
					}
					state->currentDraft = res.draft;
					QString display = res.draft;
					if (!res.chineseMeaning.isEmpty()) {
						display += u"\n\n中文意思：\n"_q + res.chineseMeaning;
					}
					state->label->setText(display);
				});
		};

		box->addLeftButton(rpl::single(u"换一个"_q), [=] {
			if (!state->loading) {
				(*runGenerate)(state->currentDraft);
			}
		});
		box->addButton(rpl::single(u"填入输入框"_q), [=] {
			if (state->currentDraft.isEmpty()) {
				return;
			}
			const auto draft = state->currentDraft;
			box->closeBox();
			InsertTextIntoChatInput(controller, peer, draft);
		});
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });

		(*runGenerate)(QString());
	}));
}

void FillQuickRepliesSubmenu(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer,
		not_null<Ui::PopupMenu*> menu) {
	const auto settings = Storage::Instance().settings();
	const auto replies = ParseQuickReplies(settings.quickReplies);
	if (replies.isEmpty()) {
		menu->addAction(u"去设置常用话术…"_q, [=] {
			controller->showSettings(Settings::AyuAiTranslateId());
		}, &st::menuIconSettings);
		return;
	}

	const auto weakController = base::make_weak(controller.get());
	const auto peerId = peer->id;
	const auto userId = static_cast<qint64>(peer->session().userId().bare);
	for (const auto &reply : replies) {
		const auto label = PreviewValue(reply, u"话术"_q);
		menu->addAction(label, [=] {
			const auto sc = weakController.get();
			if (!sc) {
				return;
			}
			const auto targetPeer = sc->session().data().peer(peerId);
			const auto history = targetPeer->owner().history(targetPeer);
			const auto chatCfg = Storage::Instance().chatConfig(
				userId,
				static_cast<qint64>(peerId.value));
			const auto cfg = Storage::Instance().settings();

			// Translate quick reply into customer's language if configured and chat uses outgoing translation or explicit target language
			if (cfg.isConfigured()
				&& (chatCfg.outgoingEnabled
					|| !chatCfg.outgoingLang.isEmpty()
					|| chatCfg.incomingEnabled)) {
				sc->showToast(u"正在翻译话术…"_q, 2500);
				Manager::Instance().translateOutgoingPlainText(
					history,
					reply,
					[=](QString translated, QString error) {
						const auto scNow = weakController.get();
						if (!scNow) {
							return;
						}
						const auto p = scNow->session().data().peer(peerId);
						if (!error.isEmpty() || translated.trimmed().isEmpty()) {
							scNow->showToast(
								u"翻译失败：%1，已填入中文原文"_q.arg(error),
								4000);
							InsertTextIntoChatInput(scNow, p, reply);
						} else {
							InsertTextIntoChatInput(scNow, p, translated);
						}
					});
			} else {
				InsertTextIntoChatInput(sc, targetPeer, reply);
			}
		});
	}
}

void ShowAiSummaryBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	const auto settings = Storage::Instance().settings();
	if (!settings.isConfigured()) {
		controller->showToast(u"请先在设置 → NCTG → AI 翻译里配置模型"_q, 5000);
		return;
	}

	const auto history = peer->owner().history(peer);
	const auto unreadCount = history->unreadCount();
	const auto fetchUnread = (unreadCount > 0);
	const auto limit = fetchUnread ? std::clamp(unreadCount, 10, 80) : 50;
	const auto chatTitle = peer->name();
	const auto myName = peer->session().user()->name();
	const auto session = &peer->session();

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"AI 总结 · "_q + chatTitle));
		box->setWidth(st::boxWideWidth);

		struct State {
			QString summaryText;
			Ui::FlatLabel *label = nullptr;
		};
		const auto state = box->lifetime().make_state<State>();
		state->label = box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(u"正在读取消息…"_q),
				st::boxLabel),
			st::boxRowPadding);
		state->label->setSelectable(true);

		box->addLeftButton(rpl::single(u"复制"_q), [=] {
			if (!state->summaryText.isEmpty()) {
				QGuiApplication::clipboard()->setText(state->summaryText);
				controller->showToast(u"已复制"_q, 2000);
			}
		});
		box->addButton(tr::lng_close(), [=] { box->closeBox(); });

		const auto weakBox = base::make_weak(box.get());
		const auto runSummarize = [=](std::vector<QString> lines) {
			if (!weakBox) {
				return;
			}
			if (lines.empty()) {
				state->label->setText(fetchUnread
					? u"没有可总结的未读文字消息。"_q
					: u"没有可总结的文字消息。"_q);
				return;
			}
			state->label->setText(u"正在总结 %1 条消息…"_q.arg(lines.size()));
			Client::Instance().summarizeChat(
				chatTitle,
				myName,
				fetchUnread,
				lines,
				[=](QString summary, QString error) {
					if (!weakBox) {
						return;
					}
					if (!error.isEmpty()) {
						state->label->setText(u"总结失败：%1"_q.arg(error));
						return;
					}
					state->summaryText = summary;
					state->label->setText(summary);
				});
		};

		session->api().request(MTPmessages_GetHistory(
			peer->input(),
			MTP_int(0),
			MTP_int(0),
			MTP_int(0),
			MTP_int(limit),
			MTP_int(0),
			MTP_int(0),
			MTP_long(0)
		)).done([=](const MTPmessages_Messages &result) {
			if (!weakBox) {
				return;
			}
			std::vector<QString> lines;
			const auto handleList = [&](
					const QVector<MTPMessage> &msgs,
					const MTPVector<MTPUser> &users,
					const MTPVector<MTPChat> &chats) {
				session->data().processUsers(users);
				session->data().processChats(chats);
				for (auto it = msgs.rbegin(); it != msgs.rend(); ++it) {
					it->match([&](const MTPDmessage &m) {
						const auto text = qs(m.vmessage()).trimmed();
						if (text.isEmpty()) {
							return;
						}
						const auto timeStr = QDateTime::fromSecsSinceEpoch(
							m.vdate().v).toString(u"MM-dd hh:mm"_q);
						QString sender;
						if (m.is_out()) {
							sender = u"我"_q;
						} else if (const auto from = m.vfrom_id()) {
							sender = FormatPeerDisplayName(
								session,
								peerFromMTP(*from));
						} else {
							sender = chatTitle;
						}
						lines.push_back(u"[%1] %2: %3\n"_q
							.arg(timeStr, sender, text.left(500)));
					}, [](const auto &) {});
				}
			};
			result.match([&](const MTPDmessages_messages &d) {
				handleList(d.vmessages().v, d.vusers(), d.vchats());
			}, [&](const MTPDmessages_messagesSlice &d) {
				handleList(d.vmessages().v, d.vusers(), d.vchats());
			}, [&](const MTPDmessages_channelMessages &d) {
				handleList(d.vmessages().v, d.vusers(), d.vchats());
			}, [](const MTPDmessages_messagesNotModified &) {});

			runSummarize(std::move(lines));
		}).fail([=](const MTP::Error &error) {
			if (!weakBox) {
				return;
			}
			state->label->setText(u"读取消息失败：%1"_q.arg(error.type()));
		}).send();
	}));
}

void ShowAiLeadsBox(not_null<Window::SessionController*> controller) {
	const auto settings = Storage::Instance().settings();
	const auto leads = Storage::Instance().leads();

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"客户线索"_q));
		box->setWidth(st::boxWideWidth);

		if (settings.leadKeywords.trimmed().isEmpty() && leads.empty()) {
			box->addRow(
				object_ptr<Ui::FlatLabel>(
					box,
					rpl::single(u"还没有设置关键词。在 设置 → NCTG → AI 翻译 → 客户关键词 里填上你关心的词（例如 claude, api, 求购, price），任何群里有人提到就会提醒你并记在这里。"_q),
					st::boxLabel),
				st::boxRowPadding);
		} else if (leads.empty()) {
			box->addRow(
				object_ptr<Ui::FlatLabel>(
					box,
					rpl::single(u"还没有人提到你的关键词。"_q),
					st::boxLabel),
				st::boxRowPadding);
		} else {
			const auto currentUserId = static_cast<qint64>(
				controller->session().userId().bare);
			for (const auto &rec : leads) {
				const auto timeStr = QDateTime::fromSecsSinceEpoch(rec.date)
					.toString(u"MM-dd hh:mm"_q);
				const auto header = u"%1 · %2"_q.arg(rec.chat, timeStr);
				box->addRow(
					object_ptr<Ui::FlatLabel>(
						box,
						rpl::single(header),
						st::boxDividerLabel),
					st::boxRowPadding);
				box->addRow(
					object_ptr<Ui::FlatLabel>(
						box,
						rpl::single(rec.from + u": "_q + rec.text.simplified()),
						st::boxLabel),
					st::boxRowPadding);
				const auto jumpBtn = box->addRow(
					object_ptr<Ui::SettingsButton>(
						box,
						rpl::single(u"查看（关键词：%1）"_q.arg(rec.keyword)),
						st::settingsButtonNoIcon),
					style::margins());
				jumpBtn->setClickedCallback([=] {
					if (rec.session == currentUserId) {
						box->closeBox();
						controller->showPeerHistory(
							PeerId(static_cast<uint64>(rec.peer)),
							Window::SectionShow::Way::ClearStack,
							MsgId(rec.msg));
					} else {
						controller->showToast(u"该线索属于另一个已登录账号"_q, 3000);
					}
				});
				Ui::AddDivider(box->verticalLayout());
			}
			box->addLeftButton(rpl::single(u"清空"_q), [=] {
				Storage::Instance().clearLeads();
				box->closeBox();
			});
		}

		box->addButton(tr::lng_close(), [=] { box->closeBox(); });
	}));
}

namespace {

struct PendingCustomer {
	PeerId peerId;
	QString name;
	QString preview;
	qint64 waitSeconds = 0;
};

std::vector<PendingCustomer> CollectPendingCustomers(
		not_null<Main::Session*> session) {
	constexpr qint64 kSevenDaysSec = 7LL * 24 * 3600;
	const auto now = static_cast<qint64>(base::unixtime::now());
	std::vector<PendingCustomer> list;

	const auto chats = session->data().chatsList();
	for (const auto &row : chats->indexed()->all()) {
		const auto history = row->history();
		if (!history) {
			continue;
		}
		const auto peer = history->peer;
		const auto user = peer->asUser();
		if (!user || user->isSelf() || user->isBot() || user->isInaccessible()) {
			continue;
		}
		const auto last = history->lastMessage();
		if (!last || last->out() || last->isService()) {
			continue;
		}
		const auto age = std::max<qint64>(0, now - static_cast<qint64>(last->date()));
		if (age > kSevenDaysSec) {
			continue;
		}
		auto snippet = last->originalText().text.trimmed().simplified();
		if (snippet.isEmpty()) {
			snippet = u"[图片 / 文件 / 贴纸]"_q;
		} else if (snippet.size() > 80) {
			snippet = snippet.left(79) + u"…"_q;
		}
		list.push_back(PendingCustomer{
			.peerId = peer->id,
			.name = peer->name(),
			.preview = snippet,
			.waitSeconds = age,
		});
	}

	std::sort(list.begin(), list.end(), [](const auto &a, const auto &b) {
		return a.waitSeconds < b.waitSeconds;
	});
	return list;
}

} // namespace

int CountPendingCustomers(not_null<Main::Session*> session) {
	return static_cast<int>(CollectPendingCustomers(session).size());
}

void ShowPendingCustomersBox(not_null<Window::SessionController*> controller) {
	const auto list = CollectPendingCustomers(&controller->session());
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"待回复客户"_q));
		box->setWidth(st::boxWideWidth);

		if (list.empty()) {
			box->addRow(
				object_ptr<Ui::FlatLabel>(
					box,
					rpl::single(u"最近 7 天没有在等你回复的私聊客户。"_q),
					st::boxLabel),
				st::boxRowPadding);
		} else {
			for (const auto &item : list) {
				const auto header = u"%1 · 等了 %2"_q.arg(
					item.name,
					FormatWaitDuration(item.waitSeconds));
				box->addRow(
					object_ptr<Ui::FlatLabel>(
						box,
						rpl::single(header),
						st::boxDividerLabel),
					st::boxRowPadding);
				box->addRow(
					object_ptr<Ui::FlatLabel>(
						box,
						rpl::single(item.preview),
						st::boxLabel),
					st::boxRowPadding);
				const auto btn = box->addRow(
					object_ptr<Ui::SettingsButton>(
						box,
						rpl::single(u"去回复"_q),
						st::settingsButtonNoIcon),
					style::margins());
				btn->setClickedCallback([=] {
					box->closeBox();
					controller->showPeerHistory(
						item.peerId,
						Window::SectionShow::Way::ClearStack,
						ShowAtUnreadMsgId);
				});
				Ui::AddDivider(box->verticalLayout());
			}
		}

		box->addButton(tr::lng_close(), [=] { box->closeBox(); });
	}));
}

void CreateStandardChatFolders(not_null<Window::SessionController*> controller) {
	const auto session = &controller->session();
	auto &filters = session->data().chatsFilters();
	if (!filters.loaded()) {
		filters.load();
		controller->showToast(u"分组还在加载，请过几秒再点一次"_q, 3500);
		return;
	}

	using Flag = Data::ChatFilter::Flag;
	struct Preset {
		QString title;
		Data::ChatFilter::Flags flags;
	};
	const std::vector<Preset> presets = {
		{ u"私聊"_q, Flag::Contacts | Flag::NonContacts },
		{ u"群组"_q, Flag::Groups },
		{ u"频道"_q, Flag::Channels },
		{ u"未读"_q, Flag::Contacts | Flag::NonContacts | Flag::Groups | Flag::Channels | Flag::Bots | Flag::NoRead | Flag::NoArchived },
	};

	const auto existing = filters.list();
	std::set<FilterId> usedIds;
	std::set<QString> existingTitles;
	for (const auto &f : existing) {
		usedIds.insert(f.id());
		existingTitles.insert(f.titleText().text.trimmed());
	}

	auto nextId = [&]() -> FilterId {
		for (FilterId id = 2; id < 255; ++id) {
			if (!usedIds.contains(id)) {
				usedIds.insert(id);
				return id;
			}
		}
		return 0;
	};

	for (const auto &preset : presets) {
		if (existingTitles.contains(preset.title)) {
			continue;
		}
		const auto id = nextId();
		if (!id) {
			break;
		}
		const auto filter = Data::ChatFilter(
			id,
			Data::ChatFilterTitle{ TextWithEntities{ preset.title }, false },
			QString(),
			std::nullopt,
			preset.flags,
			{},
			{},
			{});
		const auto tl = filter.tl();
		filters.apply(MTP_updateDialogFilter(
			MTP_flags(MTPDupdateDialogFilter::Flag::f_filter),
			MTP_int(id),
			tl));
		session->api().request(MTPmessages_UpdateDialogFilter(
			MTP_flags(MTPmessages_UpdateDialogFilter::Flag::f_filter),
			MTP_int(id),
			tl
		)).send();
	}

	controller->showToast(
		u"已建好「私聊 / 群组 / 频道 / 未读」分组，显示在聊天列表左侧。想改名、加减分组，在 设置 → 文件夹 里调整"_q,
		6000);
}

} // namespace Ayu::AiTranslate

namespace Settings {

using namespace Builder;
using namespace AyuBuilder;
using namespace Ayu::AiTranslate;
using AiStorage = Ayu::AiTranslate::Storage;

namespace {

rpl::producer<SettingsData> SettingsValue() {
	return rpl::single(rpl::empty)
		| rpl::then(AiStorage::Instance().settingsChanged())
		| rpl::map([] { return AiStorage::Instance().settings(); });
}

void BuildApiSection(SectionBuilder &builder) {
	builder.addSubsectionTitle(rpl::single(u"模型接口（OpenAI 兼容格式）"_q));
	const auto controller = builder.controller();

	builder.addButton({
		.id = u"ayu/aiTranslate/baseUrl"_q,
		.title = rpl::single(u"接口地址"_q),
		.st = &st::settingsButtonNoIcon,
		.label = SettingsValue() | rpl::map([](const SettingsData &s) {
			return PreviewValue(s.baseUrl, u"未设置"_q);
		}),
		.onClick = [=] {
			if (!controller) return;
			const auto cur = AiStorage::Instance().settings().baseUrl;
			ShowTextInputBox(
				controller,
				u"接口地址"_q,
				u"https://api.openai.com/v1"_q,
				cur,
				false,
				u"支持 OpenAI、DeepSeek、通义千问、Kimi、智谱、各种中转站等 OpenAI 兼容接口。接口地址填到 /v1 为止，例如 https://api.deepseek.com/v1。"_q,
				[](QString val) {
					auto cfg = AiStorage::Instance().settings();
					cfg.baseUrl = val.trimmed().isEmpty()
						? u"https://api.openai.com/v1"_q
						: val.trimmed();
					AiStorage::Instance().saveSettings(cfg);
				});
		},
		.keywords = { u"api"_q, u"url"_q, u"openai"_q },
	});

	builder.addButton({
		.id = u"ayu/aiTranslate/apiKey"_q,
		.title = rpl::single(u"API 密钥"_q),
		.st = &st::settingsButtonNoIcon,
		.label = SettingsValue() | rpl::map([](const SettingsData &s) {
			return s.apiKey.trimmed().isEmpty() ? u"未设置"_q : u"已设置"_q;
		}),
		.onClick = [=] {
			if (!controller) return;
			ShowApiKeyBox(controller);
		},
		.keywords = { u"key"_q, u"token"_q },
	});

	builder.addButton({
		.id = u"ayu/aiTranslate/model"_q,
		.title = rpl::single(u"模型名称"_q),
		.st = &st::settingsButtonNoIcon,
		.label = SettingsValue() | rpl::map([](const SettingsData &s) {
			return PreviewValue(s.model, u"未设置"_q);
		}),
		.onClick = [=] {
			if (!controller) return;
			const auto weak = base::make_weak(controller);
			controller->showToast(u"正在获取模型列表…"_q, 2500);
			Client::Instance().fetchModels([=](QStringList models, QString err) {
				const auto sc = weak.get();
				if (!sc) return;
				if (!err.isEmpty() || models.isEmpty()) {
					sc->showToast(
						u"获取模型列表失败：%1，请手动输入"_q.arg(err),
						4500);
					ShowManualModelBox(sc);
				} else {
					ShowModelPickerBox(sc, models);
				}
			});
		},
		.keywords = { u"model"_q, u"gpt"_q, u"deepseek"_q, u"claude"_q },
	});

	builder.addButton({
		.id = u"ayu/aiTranslate/test"_q,
		.title = rpl::single(u"测试连接"_q),
		.st = &st::settingsButtonNoIcon,
		.onClick = [=] {
			if (!controller) return;
			const auto weak = base::make_weak(controller);
			controller->showToast(u"正在测试…"_q, 3000);
			Client::Instance().testConnection([=](QString reply, QString err) {
				const auto sc = weak.get();
				if (!sc) return;
				if (!err.isEmpty()) {
					sc->showToast(u"连接失败：%1"_q.arg(err), 5000);
				} else {
					sc->showToast(u"连接成功！模型回复：%1"_q.arg(reply), 5000);
				}
			});
		},
	});

	builder.addSkip();
	builder.addDividerText(rpl::single(
		u"支持 OpenAI、DeepSeek、通义千问、Kimi、智谱、各种中转站等 OpenAI 兼容接口。接口地址填到 /v1 为止，例如 https://api.deepseek.com/v1。"_q));
}

void BuildTranslationModeSection(SectionBuilder &builder) {
	builder.addSkip();
	builder.addSubsectionTitle(rpl::single(u"翻译方式"_q));
	const auto controller = builder.controller();

	builder.addButton({
		.id = u"ayu/aiTranslate/prompt"_q,
		.title = rpl::single(u"自定义要求（术语 / 语气）"_q),
		.st = &st::settingsButtonNoIcon,
		.label = SettingsValue() | rpl::map([](const SettingsData &s) {
			return PreviewValue(s.customPrompt, u"未填写"_q);
		}),
		.onClick = [=] {
			if (!controller) return;
			ShowTextInputBox(
				controller,
				u"自定义要求"_q,
				u"例如：我们是做跨境服务的，专业术语保持原样；语气友好、简洁"_q,
				AiStorage::Instance().settings().customPrompt,
				true,
				QString(),
				[](QString val) {
					auto cfg = AiStorage::Instance().settings();
					cfg.customPrompt = val;
					AiStorage::Instance().saveSettings(cfg);
				});
		},
		.keywords = { u"prompt"_q },
	});

	builder.addButton({
		.id = u"ayu/aiTranslate/reasoning"_q,
		.title = rpl::single(u"思考强度（影响速度）"_q),
		.st = &st::settingsButtonNoIcon,
		.label = SettingsValue() | rpl::map([](const SettingsData &s) {
			return ReasoningLabel(s.reasoningEffort);
		}),
		.onClick = [=] {
			if (!controller) return;
			const std::vector<QString> values = {
				u"minimal"_q,
				u"low"_q,
				u"medium"_q,
				QString(),
			};
			const std::vector<QString> labels = {
				u"最快（minimal）"_q,
				u"快（low，推荐）"_q,
				u"中等（medium）"_q,
				u"不设置（模型默认，最慢）"_q,
			};
			const auto cur = AiStorage::Instance().settings().reasoningEffort;
			int idx = 3;
			for (int i = 0; i < static_cast<int>(values.size()); ++i) {
				if (values[i] == cur) {
					idx = i;
					break;
				}
			}
			controller->show(Box([=](not_null<Ui::GenericBox*> box) {
				SingleChoiceBox(box, {
					.title = rpl::single(u"思考强度"_q),
					.options = labels,
					.initialSelection = idx,
					.callback = [=](int chosen) {
						auto cfg = AiStorage::Instance().settings();
						cfg.reasoningEffort = values[chosen];
						AiStorage::Instance().saveSettings(cfg);
					},
				});
			}));
		},
	});

	builder.addButton({
		.id = u"ayu/aiTranslate/context"_q,
		.title = rpl::single(u"参考上下文条数"_q),
		.st = &st::settingsButtonNoIcon,
		.label = SettingsValue() | rpl::map([](const SettingsData &s) {
			return ContextSizeLabel(s.contextSize);
		}),
		.onClick = [=] {
			if (!controller) return;
			const std::vector<int> counts = { 0, 4, 6, 10, 15, 20 };
			std::vector<QString> labels;
			int idx = 2;
			const auto cur = AiStorage::Instance().settings().contextSize;
			for (int i = 0; i < static_cast<int>(counts.size()); ++i) {
				labels.push_back(ContextSizeLabel(counts[i]));
				if (counts[i] == cur) {
					idx = i;
				}
			}
			controller->show(Box([=](not_null<Ui::GenericBox*> box) {
				SingleChoiceBox(box, {
					.title = rpl::single(u"参考上下文条数"_q),
					.options = labels,
					.initialSelection = idx,
					.callback = [=](int chosen) {
						auto cfg = AiStorage::Instance().settings();
						cfg.contextSize = counts[chosen];
						AiStorage::Instance().saveSettings(cfg);
					},
				});
			}));
		},
	});

	builder.addSkip();
	builder.addDividerText(rpl::single(
		u"GPT-5/6 这类“思考型”模型会先思考再回答，思考强度越低越快，翻译用“快”或“最快”就够了；模型不支持时会自动去掉这个参数。上下文条数越多越准，但越慢、越费钱。每个聊天要不要翻译、对方用什么语言，在聊天右侧的资料面板里单独设置。"_q));
}

void BuildSalesSection(SectionBuilder &builder, AyuSectionBuilder &ayu) {
	builder.addSkip();
	builder.addSubsectionTitle(rpl::single(u"销售助手"_q));
	const auto controller = builder.controller();

	ayu.addToggle({
		.id = u"ayu/aiTranslate/autoPrivate"_q,
		.title = rpl::single(u"外语私聊自动翻译"_q),
		.getter = [] { return AiStorage::Instance().settings().autoPrivate; },
		.setter = [](bool enabled) {
			auto cfg = AiStorage::Instance().settings();
			cfg.autoPrivate = enabled;
			AiStorage::Instance().saveSettings(cfg);
		},
	});

	builder.addButton({
		.id = u"ayu/aiTranslate/business"_q,
		.title = rpl::single(u"业务资料"_q),
		.st = &st::settingsButtonNoIcon,
		.label = SettingsValue() | rpl::map([](const SettingsData &s) {
			return PreviewValue(s.businessProfile, u"未填写"_q);
		}),
		.onClick = [=] {
			if (!controller) return;
			ShowTextInputBox(
				controller,
				u"业务资料"_q,
				u"写清楚你卖什么、价格、付款方式、售后规则…"_q,
				AiStorage::Instance().settings().businessProfile,
				true,
				QString(),
				[](QString val) {
					auto cfg = AiStorage::Instance().settings();
					cfg.businessProfile = val;
					AiStorage::Instance().saveSettings(cfg);
				});
		},
		.keywords = { u"business"_q, u"profile"_q },
	});

	builder.addButton({
		.id = u"ayu/aiTranslate/quick"_q,
		.title = rpl::single(u"常用话术"_q),
		.st = &st::settingsButtonNoIcon,
		.label = SettingsValue() | rpl::map([](const SettingsData &s) {
			const auto n = ParseQuickReplies(s.quickReplies).size();
			return (n > 0) ? u"%1 条"_q.arg(n) : u"未填写"_q;
		}),
		.onClick = [=] {
			if (!controller) return;
			ShowTextInputBox(
				controller,
				u"常用话术"_q,
				u"每条话术之间空一行…"_q,
				AiStorage::Instance().settings().quickReplies,
				true,
				u"每条话术之间空一行。在聊天右上角菜单或聊天列表右键菜单里点「常用话术」，会自动翻译成对方的语言并填进输入框。"_q,
				[](QString val) {
					auto cfg = AiStorage::Instance().settings();
					cfg.quickReplies = val;
					AiStorage::Instance().saveSettings(cfg);
				});
		},
		.keywords = { u"quick"_q, u"reply"_q },
	});

	builder.addSkip();
	builder.addDividerText(rpl::single(
		u"开启「外语私聊自动翻译」后，客户第一次用外语私聊你，这个聊天会自动打开双向翻译；你手动关掉过的聊天不会再自动打开。业务资料会用在「AI 帮我回复」和「AI 总结消息」里：右键客户的消息或在聊天右上角菜单选「AI 帮我回复」，会按客户的语言写好回复草稿，确认后填进输入框。「常用话术」在聊天右上角菜单和聊天列表右键菜单里，点一下会翻译成对方的语言再填进输入框。"_q));
}

void BuildLeadsSection(SectionBuilder &builder) {
	builder.addSkip();
	builder.addSubsectionTitle(rpl::single(u"客户线索"_q));
	const auto controller = builder.controller();

	builder.addButton({
		.id = u"ayu/aiTranslate/leads"_q,
		.title = rpl::single(u"客户关键词"_q),
		.st = &st::settingsButtonNoIcon,
		.label = SettingsValue() | rpl::map([](const SettingsData &s) {
			const auto n = ParseLeadKeywords(s.leadKeywords).size();
			return (n > 0) ? u"%1 个"_q.arg(n) : u"未填写"_q;
		}),
		.onClick = [=] {
			if (!controller) return;
			ShowTextInputBox(
				controller,
				u"客户关键词"_q,
				u"用逗号或换行分隔，例如：claude, bedrock, api key, 求购, price, 额度"_q,
				AiStorage::Instance().settings().leadKeywords,
				true,
				QString(),
				[](QString val) {
					auto cfg = AiStorage::Instance().settings();
					cfg.leadKeywords = val;
					AiStorage::Instance().saveSettings(cfg);
				});
		},
		.keywords = { u"lead"_q, u"keyword"_q },
	});

	builder.addButton({
		.id = u"ayu/aiTranslate/leadsList"_q,
		.title = rpl::single(u"查看最近的线索"_q),
		.st = &st::settingsButtonNoIcon,
		.onClick = [=] {
			if (!controller) return;
			ShowAiLeadsBox(controller);
		},
	});

	builder.addSkip();
	builder.addDividerText(rpl::single(
		u"任何群或私聊里有人提到这些词（英文按整词、不分大小写匹配；开了 AI 翻译的聊天也会用译文匹配中文关键词），会弹出提醒、闪烁任务栏，并记在主菜单的「客户线索」里。频道和机器人的消息不提醒。\n在聊天右上角菜单或聊天列表右键里选「AI 总结消息」，可以把未读消息总结成要点，并列出商机和需要你回复的消息。"_q));
	builder.addSkip();
}

const auto kMeta = BuildHelper({
	.id = AyuAiTranslate::Id(),
	.parentId = AyuMain::Id(),
	.title = &tr::ayu_CategoryAiTranslate,
	.icon = &st::menuIconTranslate,
}, [](SectionBuilder &builder) {
	AyuSectionBuilder ayu(builder);
	BuildApiSection(builder);
	BuildTranslationModeSection(builder);
	BuildSalesSection(builder, ayu);
	BuildLeadsSection(builder);
});

} // namespace

rpl::producer<QString> AyuAiTranslate::title() {
	return tr::ayu_CategoryAiTranslate();
}

AyuAiTranslate::AyuAiTranslate(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller) {
	setupContent();
}

void AyuAiTranslate::setupContent() {
	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	build(content, kMeta.build);
	Ui::ResizeFitChild(this, content);
}

Type AyuAiTranslateId() {
	return AyuAiTranslate::Id();
}

} // namespace Settings
