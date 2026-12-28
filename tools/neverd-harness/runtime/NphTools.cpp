//===- NphTools.cpp - Harness consumer of shared ND tools -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep action validation, cancellation and receipts in NPH, not the model SDK.
//===----------------------------------------------------------------------===//
#include "NphTools.h"

#include "ToolHub.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QPointer>
#include <QRegularExpression>
#include <QTimer>
#include <algorithm>

namespace neverd::harness {
namespace {
// A Read effect alone is not enough: it also describes delegation, scripts
// and provider calls. New tools stay out until their scope is reviewed.
bool projectRead(const tools::ToolInfo &tool) {
  if (tool.Action.Effect != plugin::ActionEffect::Read)
    return false;
  const auto &id = tool.Tool.Id;
  return id == "tool_search" || id == "list_objects" ||
         id == "search_project_files" || id == "read_project_file" ||
         id == "read_evidence" || id == "read_research_plan" ||
         id == "read_file_bytes" || id == "inspect_binary" ||
         id == "inspect_binary_overview" || id == "list_functions" ||
         id == "inspect_function" || id == "list_xrefs" ||
         id == "read_decompilation" || id == "list_script_code" ||
         id == "read_script_code" || id == "ask_advisor" ||
         id == "submit_result" || id == "report_goal_progress" ||
         id == "end_turn";
}

QString searchText(QString text) {
  static const QRegularExpression separators(R"([^\p{L}\p{N}]+)");
  return text.toCaseFolded().replace(separators, " ").simplified();
}

bool mentions(const QString &text, const QString &name) {
  const auto phrase = searchText(name);
  if (phrase.isEmpty())
    return false;
  if (std::any_of(phrase.begin(), phrase.end(),
                  [](QChar c) { return c.unicode() > 127; }))
    return text.contains(phrase);
  return text.contains(' ' + phrase + ' ');
}
} // namespace

plugin::Json NphTools::json(const QJsonObject &object) {
  return plugin::Json::parse(
      QJsonDocument(object).toJson(QJsonDocument::Compact).toStdString());
}
QJsonObject NphTools::object(const plugin::Json &value) {
  return QJsonDocument::fromJson(QByteArray::fromStdString(value.dump()))
      .object();
}
void NphTools::succeed(const std::shared_ptr<plugin::ActionCall> &call,
                       const QJsonObject &result) {
  call->succeed(json(result));
}
QJsonObject NphTools::stringParameter(const QString &id, const QString &title,
                                      int maxLength) {
  return {{"id", id},
          {"title", title.isEmpty() ? id : title},
          {"type", "string"},
          {"default", ""},
          {"maxLength", maxLength}};
}
NphTools::NphTools(QString project, QString session, QObject *parent)
    : QObject(parent), Control(std::make_shared<plugin::Executor>()),
      Host([control = Control](auto work) {
        // Process completion and NPH lease retirement must run on the same
        // queue, as in the workbench's PluginJobs.
        control->post(std::move(work));
        QTimer::singleShot(0, QCoreApplication::instance(),
                           [control] { control->drain(); });
      }),
      Actions(Host),
      Registry(
          Host, Actions, [this] { return Environment; },
          [this](const auto &tool, const auto &) {
            // ToolRegistry checks this both at resolution (including
            // deferred discovery) and again before invoking the action.
            if (Access != ToolAccess::Full &&
                (Access != ToolAccess::ReadOnly ||
                 Host.ownerOf(tool.Token) != Component || !projectRead(tool)))
              return plugin::Diagnostic{"permission_denied",
                                        "Not permitted by chat tool access."};
            return Hub ? Hub->policy(tool) : plugin::Diagnostic{};
          },
          [this](const tools::Operation &operation) {
            if (!plugin::terminal(operation.Result.Phase))
              return;
            const QString id = QString::fromStdString(operation.CallId);
            auto done = Pending.take(id);
            if (!done)
              return;
            Operations.remove(id);
            if (Receipt)
              Receipt(object(tools::describeOperation(operation)),
                      operation.Tool.Action.Effect);
            // The gateway assigns unique call IDs and has no continuation
            // or receipt API. Do not retain every payload until disconnect.
            if (Hub && Hub->external())
              Registry.forgetCompleted(operation.Id);
            if (operation.Result.Phase == plugin::ActionPhase::Succeeded) {
              // Process tools may return scalars or arrays, not just objects.
              const auto &data = operation.Result.Data;
              if (Host.ownerOf(operation.Tool.Token) != Component)
                done(object({{"data", data}}));
              else
                done(object(data));
            } else
              done({{"error_code",
                     QString::fromStdString(operation.Result.Error.Code)},
                    {"error",
                     QString::fromStdString(operation.Result.Error.Message)},
                    {"cancelled", operation.Result.Phase ==
                                      plugin::ActionPhase::Cancelled}});
          }),
      Session(std::move(session)) {
  plugin::Diagnostic error;
  auto owner = Host.createOwner(Host.root(), plugin::OwnerKind::Project,
                                project.toStdString(), error);
  if (!owner || !Host.activate(*owner, error)) {
    SetupError = QString::fromStdString(error.Message);
    return;
  }
  Environment.Project = *owner;
  Environment.Context = {{"loaded", true},
                         {"project_id", project.toStdString()},
                         {"epoch", Session.toStdString()},
                         {"revision", "0"},
                         {"profile", "agent"}};
  auto component =
      Host.createOwner(*owner, plugin::OwnerKind::Component, "agent", error);
  if (!component)
    SetupError = QString::fromStdString(error.Message);
  else
    Component = *component;
}
NphTools::~NphTools() {
  Registry.setObserver({});
  cancel();
}

void NphTools::prepareHub(const QString &home, bool external,
                          std::function<void(QString)> done) {
  if (Access != ToolAccess::Full || home.isEmpty() || !SetupError.isEmpty())
    return done(SetupError);
  Hub = std::make_unique<ToolHub>(*this, home, external);
  Hub->prepare(std::move(done));
}

bool NphTools::add(const QString &name, const QString &description,
                   const QJsonArray &parameters, Handler handler,
                   QString &error, plugin::ActionEffect effect, bool concurrent,
                   Availability available) {
  if (!SetupError.isEmpty()) {
    error = SetupError;
    return false;
  }
  plugin::ActionDefinition definition;
  definition.PluginId = "neverd-harness";
  definition.Id = name.toStdString();
  definition.Title = definition.Id;
  definition.Version = "1";
  definition.Description = description.toStdString();
  definition.Parameters = plugin::Json::parse(
      QJsonDocument(parameters).toJson(QJsonDocument::Compact).toStdString());
  // NPH accepts opaque object fields. Their owning service can additionally
  // describe the nested input to the model without changing the plugin ABI.
  QJsonObject schemas;
  for (auto &field : definition.Parameters) {
    const auto schema = field.find("model_schema");
    if (schema == field.end())
      continue;
    schemas[QString::fromStdString(field.at("id").get<std::string>())] =
        object(*schema);
    field.erase(schema);
  }
  // ND owns the nested payload contract. The adapter declares openness
  // explicitly rather than pretending all discovered results share a schema.
  definition.OutputSchema = {{"type", "object"},
                             {"properties", plugin::Json::object()},
                             {"additionalProperties", true}};
  definition.Effect = effect;
  plugin::Diagnostic diagnostic;
  auto action = Actions.add(Component, std::move(definition),
                            std::move(handler), diagnostic);
  auto tool = action
                  ? Registry.add({name.toStdString(), *action, {}}, diagnostic)
                  : std::nullopt;
  if (!tool) {
    error = QString::fromStdString(diagnostic.Message);
    SetupError = name + ": " + error;
    Host.failActivation(Component, diagnostic.Message);
    return false;
  }
  if (!schemas.isEmpty())
    ParameterSchemas.insert(name, schemas);
  if (concurrent)
    Concurrent.insert(name);
  if (available)
    Available.insert(name, std::move(available));
  return true;
}
bool NphTools::addQuery(const QString &name, const QString &description,
                        const QJsonObject &schema, Handler handler,
                        QString &error, Availability available) {
  // The query provider validates the concrete arguments. Keep that same
  // schema visible to the model across the NPH action's object parameter.
  const QJsonObject arguments{{"id", "arguments"},
                              {"title", "Query arguments"},
                              {"type", "object"},
                              {"default", QJsonObject{}}};
  if (!add(name, description, {arguments}, std::move(handler), error,
           plugin::ActionEffect::Read, false, std::move(available)))
    return false;
  QuerySchemas.insert(name, schema);
  return true;
}

void NphTools::defer(const QString &name, QStringList aliases) {
  Aliases.insert(name, std::move(aliases));
}

bool NphTools::activate(QString &error) {
  if (!SetupError.isEmpty()) {
    error = SetupError;
    return false;
  }
  if (!Eager && !Aliases.isEmpty() &&
      !add(
          "tool_search",
          "Find tools by task or comma-separated exact names. Use matches "
          "on the next turn.",
          {stringParameter("query", {})},
          [this](const auto &call) {
            succeed(call, search(object(call->request().Parameters)
                                     .value("query")
                                     .toString()));
          },
          error))
    return false;
  plugin::Diagnostic diagnostic;
  if (Host.activate(Component, diagnostic))
    return true;
  error = QString::fromStdString(diagnostic.Message);
  return false;
}
QJsonArray NphTools::resolve(int step, QString &error,
                             const QString &initialRequest,
                             bool projectFileOnly) {
  Set.release();
  Tokens.clear();
  Searchable.clear();
  Deferred.clear();
  if (Hub)
    Hub->refresh();
  plugin::Diagnostic diagnostic;
  auto set = Registry.resolve(Session.toStdString(), std::to_string(step),
                              plugin::Json::object(), plugin::Json::object(),
                              diagnostic);
  if (!set) {
    error = QString::fromStdString(diagnostic.Message);
    return {};
  }
  Set = *set;
  QJsonArray result;
  QHash<QString, QJsonObject> loadedDefinitions;
  const auto task = ' ' + searchText(initialRequest) + ' ';
  for (const auto &tool : Set.tools()) {
    if (!tool.Unavailable.Code.empty())
      continue;
    const auto name =
        Hub ? Hub->name(tool) : QString::fromStdString(tool.Tool.Id);
    // Narrow the callable set, not just the model's copy of the schemas.
    // No discovery or cached token can bypass this step's selection.
    if (projectFileOnly && name != "read_project_file")
      continue;
    if (Tokens.contains(name) || Searchable.contains(name)) {
      error = QCoreApplication::translate("neverd::harness::ToolCatalog",
                                          "Duplicate public tool name: %1")
                  .arg(name);
      return {};
    }
    const auto available = Available.constFind(name);
    if (available != Available.cend() && !(*available)())
      continue;
    const auto aliases = Aliases.constFind(name);
    const bool deferred = !Eager && aliases != Aliases.cend();
    if (deferred) {
      // Search needs the description, not a serialized parameter schema.
      // Materialize the full definition only for an active registration.
      Searchable.insert(name, tool.Token);
      Deferred.append({name, QString::fromStdString(tool.Action.Description)});
      if (!initialRequest.isEmpty() &&
          (mentions(task, name) ||
           std::any_of(
               aliases->cbegin(), aliases->cend(),
               [&](const auto &alias) { return mentions(task, alias); })))
        load(name, tool.Token);
      if (!Loaded.contains(name) || Loaded.value(name) != tool.Token)
        continue;
    }
    auto value = object(tools::describeTool(tool));
    value["name"] = name;
    if (const auto schema = QuerySchemas.constFind(name);
        schema != QuerySchemas.cend()) {
      value["input_schema"] = *schema;
      if (Hub && Hub->external())
        value["mcp"] = true;
    } else {
      // Empty string defaults are NPH's internal representation of omitted
      // arguments. Keep real defaults, ranges and provider-owned schemas.
      auto input = value["input_schema"].toObject();
      auto properties = input["properties"].toObject();
      for (auto it = properties.begin(); it != properties.end(); ++it) {
        auto parameter = it.value().toObject();
        if (parameter.value("default") == "")
          parameter.remove("default");
        // A bare field name is a valid NPH title but adds no model guidance.
        if (parameter.value("description") == it.key())
          parameter.remove("description");
        it.value() = parameter;
      }
      if (input.value("required").toArray().isEmpty())
        input.remove("required");
      const auto schemas = ParameterSchemas.value(name);
      for (auto it = schemas.begin(); it != schemas.end(); ++it)
        properties[it.key()] = it.value();
      input["properties"] = properties;
      value["input_schema"] = input;
    }
    if (deferred) {
      loadedDefinitions.insert(name, value);
      continue;
    }
    Tokens.insert(name, tool.Token);
    result.append(value);
  }
  for (const auto &name : LoadedOrder)
    if (const auto definition = loadedDefinitions.constFind(name);
        definition != loadedDefinitions.cend()) {
      Tokens.insert(name, Searchable.value(name));
      result.append(*definition);
    }
  return result;
}

void NphTools::load(const QString &name, const plugin::Registration &token) {
  if (!Loaded.contains(name))
    LoadedOrder.append(name);
  Loaded.insert(name, token);
}

QJsonObject NphTools::search(const QString &query) {
  const auto normalized = searchText(query);
  if (normalized.isEmpty())
    return {
        {"error", "Supply a tool name or a short description of the task."}};
  // An explicit list is a selection, not a bag of keywords. In particular,
  // never substitute a related tool for one that disappeared on discovery.
  static const QRegularExpression separators(QStringLiteral("[,，、]"));
  static const QRegularExpression identifier(
      QStringLiteral("^[a-z][a-z0-9]*(_[a-z0-9]+)+$"));
  auto names = query.toCaseFolded().split(separators, Qt::SkipEmptyParts);
  for (auto &name : names)
    name = name.trimmed();
  names.removeDuplicates();
  if (!names.isEmpty() &&
      std::all_of(names.cbegin(), names.cend(), [&](const auto &name) {
        return identifier.match(name).hasMatch() || Aliases.contains(name) ||
               Tokens.contains(name);
      })) {
    if (names.size() > model_limits::kToolSearchResultCount)
      return {{"error", QString("Request at most %1 tool names at a time.")
                            .arg(model_limits::kToolSearchResultCount)}};
    QJsonArray found, unavailable;
    for (const auto &name : names) {
      if (auto token = Searchable.constFind(name); token != Searchable.cend()) {
        load(name, *token);
        found.append(name);
      } else if (Tokens.contains(name)) {
        found.append(name);
      } else {
        unavailable.append(name);
      }
    }
    QJsonObject result{{"tools", found}};
    if (!unavailable.isEmpty())
      result["unavailable"] = unavailable;
    return result;
  }
  auto words = normalized.split(' ', Qt::SkipEmptyParts);
  words.removeDuplicates();
  struct Match {
    QString Name;
    int Score;
    bool ExactAlias;
  };
  QList<Match> matches;
  bool hasExactAlias = false;
  for (const auto &tool : Deferred) {
    const auto &name = tool.Name;
    const auto id = searchText(name);
    if (normalized == id) {
      load(name, Searchable.value(name));
      return {{"tools", QJsonArray{name}}};
    }
    int score = normalized.contains(id) ? 8 : 0;
    bool exactAlias = false;
    for (const auto &alias : Aliases.value(name))
      if (const auto phrase = searchText(alias);
          !phrase.isEmpty() && normalized.contains(phrase)) {
        score += 4;
        exactAlias |= phrase == normalized;
      }
    hasExactAlias |= exactAlias;
    const auto description = searchText(tool.Description);
    const auto nameWords = id.split(' ');
    const auto descriptionWords = description.split(' ');
    for (const auto &word : words) {
      if (nameWords.contains(word))
        score += 2;
      else if (descriptionWords.contains(word))
        ++score;
    }
    if (score)
      matches.append({name, score, exactAlias});
  }
  std::sort(matches.begin(), matches.end(), [](const auto &a, const auto &b) {
    if (a.Score != b.Score)
      return a.Score > b.Score;
    return a.Name < b.Name;
  });
  QJsonArray found;
  for (const auto &match : matches) {
    if (hasExactAlias && !match.ExactAlias)
      continue;
    load(match.Name, Searchable.value(match.Name));
    found.append(match.Name);
    if (found.size() == model_limits::kToolSearchResultCount)
      break;
  }
  return {{"tools", found}};
}

void NphTools::call(const ModelToolCall &call, Done done) {
  if (!Tokens.contains(call.Name)) {
    done({{"error_code", "tool_absent_from_step"},
          {"error", "Tool is absent from this model step."}});
    return;
  }
  if (Hub)
    Hub->refresh();
  Pending.insert(call.Id, std::move(done));
  plugin::Diagnostic error;
  auto arguments = json(call.Arguments);
  if (QuerySchemas.contains(call.Name))
    arguments = {{"arguments", std::move(arguments)}};
  const auto operation = Registry.call(
      Set, Tokens[call.Name], call.Id.toStdString(), arguments, "", error);
  if (!operation) {
    auto completion = Pending.take(call.Id);
    if (completion)
      completion({{"error", QString::fromStdString(error.Message)}});
  } else if (Pending.contains(call.Id)) {
    Operations.insert(call.Id, QString::fromStdString(*operation));
    if (Hub)
      Hub->pollPlugins();
  }
}
void NphTools::cancel(const QString &id) {
  if (Operations.contains(id))
    Registry.cancel(Operations.value(id).toStdString());
}
void NphTools::cancel() {
  const auto operations = Operations.values();
  for (const auto &operation : operations)
    Registry.cancel(operation.toStdString());
}
void NphTools::close(std::function<void()> done) {
  cancel();
  Set.release();
  // The executor drains on the application queue. Either close callback
  // can run after the owning session has gone away.
  auto retire = [self = QPointer<NphTools>(this), done = std::move(done)] {
    if (!self)
      return;
    self->Host.close(self->Host.root(), [self, done](const auto &) {
      if (!self)
        return;
      // The close callback can run inside the plugin timer's drain.
      QTimer::singleShot(0, self.data(), [self, done] {
        self->Hub.reset();
        done();
      });
    });
  };
  if (Hub)
    Hub->shutdown(std::move(retire));
  else
    retire();
}
} // namespace neverd::harness
