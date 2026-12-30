//===- TerminalModels.cpp - Provider and per-chat settings ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Use the project's credential store and the client's correlated model
/// requests.

#include "TerminalScreen.h"
#include "models/Subscription.h"

#include <QScopedValueRollback>
#include <QUrl>
#include <QUuid>
namespace neverd::harness::terminal {
QString effortName(const QString &level) {
  if (level.isEmpty())
    return guiText("ModelSettings", "Automatic");
  if (level == "low")
    return guiText("ModelSettings", "Low");
  if (level == "medium")
    return guiText("ModelSettings", "Medium");
  if (level == "high")
    return guiText("ModelSettings", "High");
  if (level == "xhigh")
    return guiText("ModelSettings", "Extra high");
  if (level == "max")
    return guiText("ModelSettings", "Maximum");
  if (level == "none" || level == "off")
    return guiText("ModelSettings", "Off");
  return level;
}

void WorkspaceScreen::modelCommands() {
  if (!ProjectId.isEmpty()) {
    command("chatmodel", guiText("SessionModelDialog", "Model for this chat"),
            [this] {
              if (Argument.isEmpty())
                chatModel();
              else
                setChatOverride("model", Argument == "inherit"
                                             ? QVariant{}
                                             : QVariant{Argument});
            });
    command("effort", guiText("ModelSettings", "Reasoning effort"),
            [this] { effort(Argument); });
  }
  command("advanced", guiText("ModelSettings", "Advanced run settings"),
          [this] {
            provider();
            providerOptions();
          });
  command("connection", guiText("ModelSettings", "Test connection"), [this] {
    provider();
    connection();
  });
  command("advisor", guiText("AdvisorDialog", "Advisor"),
          [this] { advisor(Argument); });
}

void WorkspaceScreen::setChatOverride(QString key, QVariant value) {
  const auto target = sessionModel();
  if (!Client.modelConfigured() || field(target, "projectId").isEmpty()) {
    provider();
    return;
  }
  auto overrides = target.value("overrides").toMap();
  if (value.isValid())
    overrides[key] = value;
  else
    overrides.remove(key);
  if (Client.updateSessionModel({{"projectId", target.value("projectId")},
                                 {"sessionId", target.value("sessionId")},
                                 {"side", isSide()},
                                 {"overrides", overrides}})) {
    chat();
    auto current = sessionModel();
    Feedback = field(current, "model") + "  ·  " +
               effortName(field(current, "effort"));
  }
}

void WorkspaceScreen::chatModel() {
  const auto state = sessionModel();
  if (!Client.modelConfigured() || field(state, "projectId").isEmpty()) {
    provider();
    return;
  }
  picker(guiText("SessionModelDialog", "Model for this chat"));
  choose(guiText("ModelSettings", "Model name") + "  ·  " +
             field(state, "model"),
         [this, state] {
           ask(TerminalText::tr(
                   "Conversation model ID (empty inherits provider default)"),
               field(state, "model"), [this](const QString &model) {
                 setChatOverride("model", model.isEmpty() ? QVariant{}
                                                          : QVariant{model});
                 return false;
               });
           Back = [this] { chatModel(); };
         });
  choose(guiText("ModelSettings", "Fetch models"),
         [this] { chooseChatModel(); });
  choose(guiText("ModelSettings", "Reasoning effort") + "  ·  " +
             effortName(field(state, "effort")),
         [this] { effort(); });
  choose(guiText("SessionModelDialog", "Follow global") + "  ·  " +
             field(state, "globalModel"),
         [this] { setChatOverride("model", {}); });
  choose(guiText("SessionModelDialog", "Global model settings…"),
         [this] { provider(); });
}

void WorkspaceScreen::effort(QString requested) {
  const auto state = sessionModel();
  if (!Client.modelConfigured() || field(state, "projectId").isEmpty()) {
    provider();
    return;
  }
  const auto levels = state.value("levels").toStringList();
  requested = requested.toLower();
  if (requested == "inherit") {
    setChatOverride("effort", {});
    return;
  }
  if (!requested.isEmpty()) {
    if (requested == "auto" || requested == "default" ||
        !requested.compare(guiText("ModelSettings", "Default"),
                           Qt::CaseInsensitive))
      requested.clear();
    if (levels.contains(requested)) {
      setChatOverride("effort", requested);
      return;
    }
  }
  const auto custom = state.value("overrides").toMap();
  picker(guiText("ModelSettings", "Reasoning effort") + "  ·  " +
         field(state, "model"));
  Back = [this] { chatModel(); };
  choose((custom.contains("effort") ? "  " : "• ") +
             guiText("SessionModelDialog", "Follow global") + "  ·  " +
             effortName(field(state, "globalEffort")),
         [this] { setChatOverride("effort", {}); });
  for (const auto &level : levels) {
    const bool selected =
        custom.contains("effort") && level == field(custom, "effort");
    choose((selected ? "• " : "  ") + effortName(level),
           [this, level] { setChatOverride("effort", level); });
    Choices.back().Aliases = level.isEmpty() ? "auto" : level;
  }
}

void WorkspaceScreen::chooseChatModel() {
  provider();
  SelectingModel = true;
  browseModels();
}

void WorkspaceScreen::providerOptions() {
  picker(guiText("ModelSettings", "Model and analysis settings"));
  Back = [this] { returnToProvider(); };
  choose(guiText("ModelSettings", "Advanced run settings"),
         [this] { advancedProvider(); });
  choose(guiText("ModelSettings", "Test connection"), [this] { connection(); });
  choose(guiText("ModelSettings", "Check server limits"),
         [this] { checkModelContext(); });
  const auto active = field(ProviderConfig, "subscription");
  if (active.isEmpty() && ProviderConfig.contains("autoProtocol")) {
    const bool automatic = ProviderConfig.value("autoProtocol").toBool();
    choose((automatic ? "[✓] " : "[ ] ") +
               guiText("ModelSettings", "Automatic (by model)"),
           [this, automatic] {
             ProviderConfig["autoProtocol"] = !automatic;
             ProviderConfig.remove("capabilities");
             PickedModel.clear();
             returnToProvider();
             ProviderInputs[0]->TakeFocus();
           });
  }
  if (active.isEmpty() &&
      field(Client.modelSettings(), "subscription").isEmpty())
    choose(guiText("ModelSettings", "Reload key from system keychain"), [this] {
      Client.reloadCredential();
      returnToProvider();
    });
  if (ProviderConfig.value("hasKey").toBool()) {
    auto title = guiText("ModelSettings", "Remove saved key");
    choose((ClearKey ? "[✓] " : "[ ] ") + title, [this, title] {
      if (ClearKey) {
        ClearKey = false;
        providerOptions();
        return;
      }
      confirm(
          title, QString::fromStdString(ProviderValues[1]),
          [this] {
            ClearKey = true;
            setProviderValue(3, {});
            returnToProvider();
          },
          [this] { providerOptions(); });
    });
  }
  if (!Client.subscriptionLogin().contains("status") ||
      Client.credentialBusy() ||
      ProviderConfig.value("subscriptionDraft").toBool() ||
      active != field(Client.modelSettings(), "subscription"))
    return;
  for (auto plan : {Subscription::Grok, Subscription::OpenCodeGo}) {
    const auto name = subscriptionName(plan);
    const auto id = subscriptionId(plan);
    if (Client.savedSubscriptions().contains(id)) {
      choose(
          guiText("SubscriptionConnection", "Switch") + " · " + name,
          [this, id, name] {
            provider(Client.savedSubscriptions().value(id).toMap());
            Feedback =
                guiText("SubscriptionConnection", "Save to use %1.").arg(name);
          });
      continue;
    }
    const auto title =
        guiText("SubscriptionConnection", "Sign in with %1").arg(name);
    choose(active == id ? guiText("SubscriptionConnection", "Sign in again") +
                              " · " + name
                        : title,
           [this, id, name, title] {
             reader(title, guiText("SubscriptionConnection",
                                   "Requesting a code from %1…")
                               .arg(name));
             Back = [this] { returnToProvider(); };
             CheckingSubscription = true;
             Client.beginSubscriptionLogin(id);
           });
  }
  if (!active.isEmpty()) {
    const auto name = guiText("SubscriptionConnection", "Custom API");
    choose(guiText("SubscriptionConnection", "Switch") + " · " + name, [this,
                                                                        name] {
      provider(Client.savedApiSettings());
      Feedback = guiText("SubscriptionConnection", "Save to use %1.").arg(name);
    });
    choose(guiText("SubscriptionConnection", "Sign out…"), [this, active] {
      confirm(
          guiText("SubscriptionConnection", "Sign out of %1?")
              .arg(subscriptionName(subscriptionFor(active))),
          guiText("SubscriptionConnection",
                  "This removes the saved login and restores "
                  "the previous API settings."),
          [this, active] {
            if (Client.signOutSubscription(active))
              provider();
          },
          [this] { returnToProvider(); });
    });
  }
}

void WorkspaceScreen::advancedProvider() {
  const QStringList levels{"", "none", "low", "medium", "high", "xhigh", "max"};
  QStringList labels;
  for (const auto &value : levels)
    labels << effortName(value);
  auto settings = ProviderConfig;
  if (!settings.contains("imageInput"))
    settings["imageInput"] = "auto";
  settings["mcpPath"] = ProviderMcp;
  options(
      {guiText("ModelSettings", "Advanced run settings"),
       settings,
       {{"timeoutSeconds",
         guiText("ModelSettings", "Request timeout · seconds")},
        {"contextTokens", guiText("ModelSettings", "Context window · tokens")},
        {"outputTokens",
         guiText("ModelSettings", "Output limit per response · tokens")},
        {"useModelDefaults", guiText("ModelSettings", "Use model defaults")},
        {"followModelContext",
         guiText("ModelSettings", "Follow model context limit")},
        {"maxAgents", guiText("ModelSettings", "Concurrent analysis tasks")},
        {"maxDepth", guiText("ModelSettings", "Maximum subtask depth")},
        {"reasoningEffort", guiText("ModelSettings", "Reasoning effort"),
         levels, labels},
        {"completionTokenField",
         guiText("ModelSettings", "Chat output field"),
         {"auto", "max_completion_tokens", "max_tokens"}},
        {"imageInput",
         guiText("ModelSettings", "Image input"),
         {"auto", "enabled", "disabled"},
         {guiText("ModelSettings", "Auto (model capabilities)"),
          guiText("ModelSettings", "Enabled"),
          guiText("ModelSettings", "Disabled")}},
        {"anthropicVersion", guiText("ModelSettings", "Anthropic API version")},
        {"mcpPath",
         guiText("ModelSettings", "External MCP server executable")}},
       guiText("ToolCenter", "Apply changes"),
       [this](const QVariantMap &data) {
         auto values = data;
         ProviderMcp = values.take("mcpPath").toString();
         ProviderConfig = values;
         returnToProvider();
       },
       [this] { providerOptions(); }});
}

QVariantMap WorkspaceScreen::providerValues() const {
  auto settings = ProviderConfig;
  settings["protocol"] = QString::fromStdString(ProviderValues[0]).trimmed();
  settings["url"] = QString::fromStdString(ProviderValues[1]).trimmed();
  settings["model"] = QString::fromStdString(ProviderValues[2]).trimmed();
  if (settings.value("model") != ProviderConfig.value("model"))
    settings.remove("capabilities");
  if (!PickedModel.isEmpty())
    settings["capabilities"] = PickedModel.value("capabilities");
  return settings;
}

void WorkspaceScreen::connection() {
  auto settings = providerValues();
  if (field(settings, "url").isEmpty() || field(settings, "model").isEmpty()) {
    returnToProvider();
    Feedback = TerminalText::tr("Enter the API URL and model ID.");
    return;
  }
  auto title = guiText("ModelSettings", "Test connection");
  confirm(
      title, field(settings, "url") + "\n" + field(settings, "model"),
      [this, settings, title] {
        Client.testConnection(
            settings, QString::fromStdString(ProviderValues[3]), ClearKey);
        reader(title, Client.connectionStatus());
        CheckingConnection = true;
        Back = [this] {
          if (Client.testingConnection())
            Client.cancelConnectionTest();
          returnToProvider();
        };
      },
      [this] { returnToProvider(); });
}

void WorkspaceScreen::checkModelContext() {
  auto settings = providerValues();
  if (field(settings, "url").isEmpty() || field(settings, "model").isEmpty()) {
    returnToProvider();
    Feedback = TerminalText::tr("Enter the API URL and model ID.");
    return;
  }
  reader(guiText("ModelSettings", "Check server limits"),
         guiText("ModelSettings", "Checking server…"));
  Back = [this] { returnToProvider(); };
  CheckingContext = true;
  Client.requestModelContext(++ContextId, settings,
                             QString::fromStdString(ProviderValues[3]),
                             ClearKey);
}

void WorkspaceScreen::receiveContext(int id, int tokens, const QString &error,
                                     const QVariantMap &capabilities) {
  if (!CheckingContext || id != ContextId)
    return;
  CheckingContext = false;
  returnToProvider();
  Screen.PostEvent(Event::Custom);
  if (tokens <= 0) {
    Feedback =
        error.isEmpty()
            ? guiText("ModelSettings",
                      "Limit unavailable. Choose a preset or enter a value.")
            : error;
    return;
  }
  PickedModel = {{"contextTokens", tokens}, {"capabilities", capabilities}};
  Feedback = guiText("ModelSettings", "Server limit · %1 tokens").arg(tokens);
}

void WorkspaceScreen::advisor(QString query) {
  auto settings = Client.modelSettings();
  if (!Client.modelConfigured()) {
    provider();
    return;
  }
  const auto server = field(settings, "url");
  const auto model = field(settings, "advisorModel");
  const auto title = guiText("AdvisorDialog", "Advisor");
  if (!query.isEmpty() && !model.isEmpty()) {
    confirm(
        guiText("AdvisorDialog", "Ask once"),
        guiText("AdvisorDialog",
                "Only this text will be sent. Your chat stays unchanged.") +
            "\n" + server + "  ·  " + model + "\n\n" + query,
        [this, query, server, model, title] {
          reader(title, guiText("neverd::harness::HarnessController",
                                "Contacting the model."));
          AdvisorRequest = QUuid::createUuid().toString(QUuid::WithoutBraces);
          Client.askAdvisor(AdvisorRequest, server, model, query);
          Back = [this] { advisor(); };
        },
        [this] { advisor(); });
    return;
  }
  picker(title + "  ·  " + model);
  choose(guiText("AdvisorDialog", "One-time question"), [this, model, title] {
    if (model.isEmpty()) {
      configureAdvisor();
      return;
    }
    edit(title + "  ·  " + model, {}, [this](const QString &text) {
      if (!text.trimmed().isEmpty())
        advisor(text);
      return false;
    });
    Back = [this] { advisor(); };
  });
  choose(guiText("ModelSettings", "Model name") + "  ·  " + model,
         [this] { configureAdvisor(); });
  choose(guiText("ModelSettings", "Fetch models"), [this] {
    provider();
    SelectingAdvisor = true;
    browseModels();
  });
  if (!AdvisorAnswer.isEmpty())
    choose(guiText("AdvisorDialog", "Latest reply"), [this] {
      reader(guiText("AdvisorDialog", "Latest reply"), AdvisorAnswer);
      Back = [this] { advisor(); };
    });
  if (model.isEmpty())
    Feedback = guiText("ModelSettings", "Choose a model");
}

void WorkspaceScreen::configureAdvisor(QString model) {
  const auto settings = Client.modelSettings();
  if (model.isEmpty())
    model = field(settings, "advisorModel");
  options(
      {guiText("AdvisorDialog", "Advisor"),
       {{"model", model},
        {"auto", settings.value("automaticAdvisor").toBool()},
        {"effort", settings.value("effortAdvisor").toBool() &&
                       model == field(settings, "advisorModel")}},
       {{"model", guiText("ModelSettings", "Model name")},
        {"auto", guiText("AdvisorDialog", "Allow automatic consultation")},
        {"effort",
         guiText("AdvisorDialog", "Use advisor for Auto effort checks")}},
       guiText("ModelSettings", "Save"),
       [this, settings](const QVariantMap &data) {
         auto apply = [this, settings, data] {
           if (Client.configureAdvisorOptions(field(settings, "url"),
                                              field(data, "model"),
                                              data.value("auto").toBool(),
                                              data.value("effort").toBool())) {
             advisor();
             Feedback = guiText("AdvisorDialog", "Advisor settings saved");
           }
         };
         QStringList disclosures;
         if (data.value("auto").toBool())
           disclosures << guiText(
               "AdvisorDialog",
               "When enabled, the main model can send one question per turn, "
               "including relevant context. No advisor tools. Extra tokens "
               "apply.");
         if (data.value("effort").toBool())
           disclosures << guiText(
               "AdvisorDialog",
               "For unclear tasks, send excerpts of the current and previous "
               "user prompts to the advisor instead of the main model for one "
               "billable check. The main model still answers.");
         if (disclosures.isEmpty())
           apply();
         else
           confirm(guiText("AdvisorDialog", "Advisor") + "  ·  " +
                       field(data, "model"),
                   disclosures.join("\n\n"), apply, [this] { showOptions(); });
       },
       [this] { advisor(); }});
}

void WorkspaceScreen::showSubscription() {
  if (!CheckingSubscription)
    return;
  const auto login = Client.subscriptionLogin();
  const auto status = field(login, "status");
  const auto id = field(login, "provider");
  const auto name = subscriptionName(subscriptionFor(id));
  if (status == "approved") {
    CheckingSubscription = false;
    Body.clear();
    provider(login.value("settings").toMap());
    Feedback = guiText("SubscriptionConnection", "Save to use %1.").arg(name);
    return;
  }
  // Replacing the code page (including a stale copy confirmation) must
  // keep the device flow alive. Leaving it through Esc still cancels.
  QScopedValueRollback rendering(CheckingSubscription, false);
  reader(guiText("SubscriptionConnection", "Sign in with %1").arg(name),
         guiText("SubscriptionConnection", "Requesting a code from %1…")
             .arg(name));
  Back = [this] { returnToProvider(); };
  if (status == "waiting") {
    const auto code = field(login, "code");
    const auto address = field(login, "url");
    Body = guiText("SubscriptionConnection",
                   "Confirm this code at %1. Do not share it.")
               .arg(address) +
           "\n\n" + code;
    if (id == "opencode-go")
      Body +=
          "\n\n" + guiText("SubscriptionConnection",
                           "Choose a workspace with Go. If Use balance is on, "
                           "excess usage may be charged to your balance.");
    // Only open the provider's public verification page. A pre-filled
    // URL would put the user's code in the browser launch arguments.
    MoreLabel = guiText("SubscriptionConnection", "Open browser");
    More = [this, address] { openDesktop(QUrl(address)); };
    ReaderKeys.push_back(
        {Event::CtrlY,
         "Ctrl-Y " + guiText("SubscriptionConnection", "Copy code"),
         [this, code] {
           QScopedValueRollback reviewing(CheckingSubscription, false);
           copyText(code, [this] { showSubscription(); });
         }});
  } else if (status == "failed") {
    Body = field(login, "message");
    MoreLabel = guiText("SubscriptionConnection", "Try again");
    More = [this, id] { Client.beginSubscriptionLogin(id); };
  }
}

void WorkspaceScreen::auxiliarySignals() {
  connect(&Client, &WorkspaceClient::subscriptionLoginChanged, this, [this] {
    showSubscription();
    Screen.PostEvent(Event::Custom);
  });
  connect(&Client, &WorkspaceClient::modelContextResolved, this,
          &WorkspaceScreen::receiveContext);
  connect(&Client, &WorkspaceClient::connectionChanged, this, [this] {
    if (CheckingConnection) {
      Body = Client.connectionStatus();
      Screen.PostEvent(Event::Custom);
    }
  });
  connect(&Client, &WorkspaceClient::advisorResolved, this,
          [this](const QString &request, const QString &answer,
                 const QString &error) {
            if (AdvisorRequest.isEmpty() || request != AdvisorRequest)
              return;
            AdvisorRequest.clear();
            if (error.isEmpty())
              AdvisorAnswer = answer;
            reader(guiText("AdvisorDialog", "Advisor"),
                   error.isEmpty() ? answer : error);
            Back = [this] { advisor(); };
            Screen.PostEvent(Event::Custom);
          });
}
} // namespace neverd::harness::terminal
