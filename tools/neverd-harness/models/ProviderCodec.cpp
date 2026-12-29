//===- ProviderCodec.cpp - Model wire protocols ---------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Preserve signed/opaque reasoning while rendering only public answer text.
//===----------------------------------------------------------------------===//

#include "ProviderCodec.h"

#include <QByteArrayView>
#include <QCoreApplication>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>
#include <utility>

namespace neverd::harness {
namespace {
struct Text {
  Q_DECLARE_TR_FUNCTIONS(neverd::harness::ProviderCodec)
};

// The Harness requests one answer. A gateway may omit the index or use
// a stable nonzero index, but never select the first of several answers.
const char *chatChoiceError(const QJsonArray &choices, qint64 &index,
                            bool streaming) {
  if (streaming && choices.isEmpty())
    return nullptr; // A usage-only frame.
  if (choices.size() != 1 || !choices.first().isObject())
    return "choices";
  const auto choice = choices.first().toObject();
  if (choice.contains("index")) {
    const auto n = choice["index"].toInteger(-1);
    if (n < 0 || (index >= 0 && n != index))
      return "choice index";
    index = n;
  }
  const auto message = choice[streaming ? "delta" : "message"].toObject();
  const auto role = message["role"];
  // Later deltas need not repeat the role. A length stop may also end
  // before the role arrives, but a completed message enters native history.
  if (!role.isUndefined())
    return role == "assistant" ? nullptr : "choice role";
  const auto stop = choice["finish_reason"];
  if (!streaming && (stop == "stop" || stop == "tool_calls"))
    return "missing assistant role";
  return nullptr;
}

bool textChatMessage(const QJsonObject &message) {
  // Apply the same test to stream deltas and a complete message. Never
  // collapse a non-text action or refusal into an empty string to retry.
  const auto content = message["content"];
  const auto calls = message["tool_calls"];
  const auto absent = [](const QJsonValue &v) {
    return v.isUndefined() || v.isNull();
  };
  return (absent(content) || content.isString()) &&
         (absent(calls) || (calls.isArray() && calls.toArray().isEmpty())) &&
         absent(message["function_call"]) && absent(message["refusal"]) &&
         absent(message["audio"]);
}
bool textMessageBlock(const QJsonObject &block) {
  const auto type = block["type"].toString();
  return type == "text" || type == "thinking" || type == "redacted_thinking";
}
// A gateway can reject a request in an HTTP 200 error envelope. Use
// protocol fields, not message prose, to distinguish these from outages.
bool providerRejection(const QJsonObject &error) {
  for (const auto key : {"code", "type"}) {
    const auto value = error[key];
    if (value == "content_filter" || value == "authentication_error" ||
        value == "permission_error")
      return true;
  }
  return false;
}
// Only explicit service failures are interruptions. An HTTP 200 stream
// can also end with a refusal or an authentication error.
bool serviceInterruption(ModelProtocol protocol, const QJsonObject &error) {
  const auto code = error["code"];
  const auto type = error["type"];
  if (protocol == ModelProtocol::Messages && type == "overloaded_error")
    return code.isUndefined() || code == type;
  return code == "server_error" &&
         (type.isUndefined() || type == "server_error" ||
          (protocol == ModelProtocol::Responses && type == "error"));
}
// A terminal message is never a user instruction. Some compatible routes
// omit the item status; an explicit status must agree with the envelope.
bool validMessage(const QJsonObject &item, bool incomplete) {
  const auto status = item["status"];
  const auto role = item["role"];
  // A cut-off item can end before the gateway supplies a role. Keep
  // its draft, but never accept a different role or promote it to success.
  if ((role != "assistant" && !(incomplete && role.isUndefined())) ||
      !item["content"].isArray() ||
      !(status.isUndefined() || status == "completed" ||
        (incomplete && status == "incomplete")))
    return false;
  for (const auto &part : item["content"].toArray()) {
    const auto block = part.toObject();
    if (block["type"] == "output_text" && !block["text"].isString())
      return false;
  }
  return true;
}
bool textResponseItem(const QJsonObject &item) {
  if (item["type"] == "reasoning")
    return true;
  if (item["type"] != "message")
    return false;
  for (const auto &part : item["content"].toArray())
    if (part.toObject()["type"] != "output_text")
      return false;
  return true;
}
} // namespace

ProviderCodec::ProviderCodec(ModelProtocol protocol) : Protocol(protocol) {}

bool ProviderCodec::contextExceeded(const QJsonObject &error) {
  // Length stops and arbitrary invalid-request errors are not input overflows.
  for (const auto *key : {"code", "type"}) {
    const auto code = error[key].toString().toLower();
    if (code == "context_length_exceeded" || code == "context_window_exceeded")
      return true;
  }
  return false;
}

QJsonObject ProviderCodec::message(const QString &role, const QString &text) {
  return {{"role", role}, {"content", text}};
}

QJsonObject ProviderCodec::request(const ModelProfile &profile,
                                   const QString &system,
                                   const QJsonArray &history,
                                   const QJsonArray &tools,
                                   QString *sentEffort) {
  QJsonObject result{{"model", profile.Model}, {"stream", true}};
  QJsonArray definitions;
  for (const auto &value : tools) {
    const auto tool = value.toObject();
    QJsonObject definition{{"name", tool["name"]},
                           {"description", tool["description"]}};
    if (profile.Protocol == ModelProtocol::Messages) {
      definition["input_schema"] = tool["input_schema"];
    } else {
      definition["parameters"] = tool["input_schema"];
      if (profile.Protocol == ModelProtocol::ChatCompletions)
        definition = {{"type", "function"}, {"function", definition}};
      else {
        definition["type"] = "function";
        definition["strict"] = false;
      }
    }
    definitions.append(definition);
  }
  if (!definitions.isEmpty())
    result["tools"] = definitions;
  auto effort = profile.ReasoningEffort;
  const bool native = profile.officialDeepSeek();
  if (native) {
    effort = profile.deepSeekEffort();
    if (profile.Protocol == ModelProtocol::Responses) {
      if (effort == "off")
        effort = "none";
    } else {
      result["thinking"] =
          QJsonObject{{"type", effort == "off" ? "disabled" : "enabled"}};
      if (effort == "off")
        effort.clear();
    }
  }
  if (!effort.isEmpty()) {
    if (profile.Protocol == ModelProtocol::ChatCompletions)
      result["reasoning_effort"] = effort;
    else
      result[profile.Protocol == ModelProtocol::Responses ? "reasoning"
                                                          : "output_config"] =
          QJsonObject{{"effort", effort}};
  }
  // A missing parameter is not evidence that the advertised default ran.
  if (sentEffort)
    *sentEffort = !effort.isEmpty()                            ? effort
                  : native && profile.ReasoningEffort == "off" ? "off"
                                                               : "default";
  if (profile.Protocol == ModelProtocol::Responses) {
    if (!system.isEmpty())
      result["instructions"] = system;
    result["input"] = history;
    result["max_output_tokens"] = profile.OutputTokens;
    result["store"] = false;
    if (!native)
      result["include"] = QJsonArray{"reasoning.encrypted_content"};
  } else if (profile.Protocol == ModelProtocol::Messages) {
    if (!system.isEmpty())
      result["system"] = system;
    result["messages"] = history;
    result["max_tokens"] = profile.OutputTokens;
  } else {
    QJsonArray messages;
    if (!system.isEmpty())
      messages.append(message("system", system));
    const bool publicChat = definitions.isEmpty() && profile.deepSeekChat();
    for (const auto &item : history) {
      if (publicChat && item.toObject().contains("reasoning_content")) {
        auto message = item.toObject();
        message.remove("reasoning_content");
        messages.append(message);
      } else {
        messages.append(item);
      }
    }
    result["messages"] = messages;
    result[profile.chatTokenField()] = profile.OutputTokens;
    result["stream_options"] = QJsonObject{{"include_usage", true}};
  }
  return result;
}

namespace {
QJsonObject toolResult(ModelProtocol protocol, const QString &id,
                       const QJsonObject &result) {
  const QString text =
      QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact));
  if (protocol == ModelProtocol::Responses)
    return {
        {"type", "function_call_output"}, {"call_id", id}, {"output", text}};
  if (protocol == ModelProtocol::ChatCompletions)
    return {{"role", "tool"}, {"tool_call_id", id}, {"content", text}};
  return {
      {"type", "tool_result"},
      {"tool_use_id", id},
      {"content", text},
      {"is_error", result["error"].isString() || result["isError"].toBool()}};
}
} // namespace

void ProviderCodec::toolResults(ModelProtocol protocol, QJsonArray &history,
                                const QList<ModelToolCall> &calls,
                                const QList<QJsonObject> &results) {
  QJsonArray blocks;
  auto &outputs = protocol == ModelProtocol::Messages ? blocks : history;
  for (qsizetype i = 0; i < calls.size(); ++i)
    outputs.append(toolResult(protocol, calls[i].Id, results[i]));
  if (!blocks.isEmpty())
    history.append(QJsonObject{{"role", "user"}, {"content", blocks}});
}

bool ProviderCodec::replaceToolResult(ModelProtocol protocol,
                                      QJsonArray &history, const QString &id,
                                      const QJsonObject &before,
                                      const QJsonObject &after) {
  if (history.isEmpty())
    return false;
  const bool nested = protocol == ModelProtocol::Messages;
  auto last = history.last().toObject();
  auto blocks = nested ? last.value("content").toArray() : QJsonArray{};
  auto &outputs = nested ? blocks : history;
  const auto expected = toolResult(protocol, id, before);
  for (qsizetype i = outputs.size(); i > 0; --i) {
    const auto item = outputs.at(i - 1).toObject();
    if (!nested && item["role"] != "tool" &&
        item["type"] != "function_call_output")
      break;
    if (item != expected)
      continue;
    outputs[i - 1] = toolResult(protocol, id, after);
    if (nested) {
      last["content"] = blocks;
      history.replace(history.size() - 1, last);
    }
    return true;
  }
  return false;
}

bool ProviderCodec::exceed(qint64 limit) {
  ExceededLimit = limit;
  Error = Text::tr("Model stream exceeds %1 bytes.").arg(limit);
  return false;
}

bool ProviderCodec::feed(const QByteArray &bytes,
                         const std::function<void(QString)> &delta) {
  if (Completed || !Error.isEmpty())
    return Error.isEmpty();
  const bool responses = Protocol == ModelProtocol::Responses;
  const auto limit = Protocol == ModelProtocol::Messages
                         ? model_limits::kMaxResponseBytes
                         : model_limits::kMaxChatStreamBytes;
  if (bytes.size() > limit - WireBytes)
    return exceed(limit);
  WireBytes += bytes.size();
  // A CR dispatches immediately (it may be the last byte of the stream).
  // Swallow just its optional LF, even when the pair straddles two reads.
  QByteArrayView rest(bytes);
  while (!rest.isEmpty()) {
    if (std::exchange(SkipLF, false) && rest.front() == '\n') {
      rest = rest.sliced(1);
      if (responses && ++IdleBytes > model_limits::kMaxResponseBytes)
        return exceed(model_limits::kMaxResponseBytes);
      continue;
    }
    const auto end = std::find_if(rest.begin(), rest.end(), [](char c) {
      return c == '\r' || c == '\n';
    });
    const auto n = end - rest.begin();
    if (n > model_limits::kMaxEventBytes - Buffer.size())
      return exceed(model_limits::kMaxEventBytes);
    Buffer.append(rest.first(n));
    if (end == rest.end())
      break;
    SkipLF = *end == '\r';
    rest = rest.sliced(n + 1);
    // Bound stalls independently of framing around useful deltas. Neither
    // comments nor empty events count as inference progress.
    if (responses &&
        (IdleBytes += Buffer.size() + 1) > model_limits::kMaxResponseBytes)
      return exceed(model_limits::kMaxResponseBytes);
    auto line = std::exchange(Buffer, {});
    // Wait for the entire first line, not just the first TCP packet.
    if (std::exchange(FirstLine, false) && line.startsWith("\xef\xbb\xbf"))
      line.remove(0, 3);
    if (line.isEmpty()) {
      if (!EventData.isEmpty()) {
        EventData.chop(1);
        if (responses && (Completed || !StopReason.isEmpty())) {
          // Reject contradictory terminal frames already in this read, but
          // tolerate a gateway's trailing compatibility marker.
          if (EventData != "[DONE]")
            return inconsistentStream();
        } else if (!event(EventData, delta) &&
                   (!responses || StopReason.isEmpty()))
          return false;
        EventData.clear();
        if (Completed && !responses)
          return true;
      }
    } else if (line == ": keep-alive") {
      ++KeepAlives;
    } else if (line.startsWith("data:")) {
      line.remove(0, 5);
      if (line.startsWith(' '))
        line.remove(0, 1);
      if (line.size() + 1 > model_limits::kMaxEventBytes - EventData.size())
        return exceed(model_limits::kMaxEventBytes);
      EventData += line;
      EventData += '\n';
    }
  }
  return Error.isEmpty();
}

bool ProviderCodec::inconsistentStream(const char *reason) {
  if (ExceededLimit)
    return false;
  Error = Text::tr(
              "Inconsistent response stream (%1); no tool calls were executed.")
              .arg(reason);
  MalformedResponse = true;
  Completed = false;
  StopReason.clear();
  Final = {};
  return false;
}

bool ProviderCodec::publicPart(const QJsonObject &event, const QJsonValue &text,
                               bool done) {
  const auto index = [](const QJsonValue &v) {
    if (v.isUndefined())
      return -1;
    const auto n = v.toInt(-1);
    return n >= 0 ? n : -2;
  };
  const int output = index(event["output_index"]);
  const int content = index(event["content_index"]);
  const auto id = event["item_id"];
  if (!text.isString() || output < -1 || content < -1 ||
      (!id.isUndefined() && !id.isString()))
    return false;
  const auto item = id.toString();
  // Anonymous gateways send a single stream of text. Bind coordinates as
  // soon as they appear, without inferring missing sequence numbers.
  if (Parts.isEmpty() ||
      (Parts.last().Output >= 0 && output > Parts.last().Output) ||
      (Parts.last().Content >= 0 && content > Parts.last().Content))
    Parts.append({output, content, item, {}, false});
  // output_item.done repeats all parts, not just the last one. Revisit
  // only sealed parts of this item; deltas cannot move the cursor back.
  auto at = Parts.size() - 1;
  if (done && content >= 0 && content < Parts.last().Content &&
      output == Parts.last().Output) {
    at -= Parts.last().Content - content;
    if (at < 0 || !Parts.at(at).Done)
      return false;
  }
  auto &part = Parts[at];
  if (part.Output < 0)
    part.Output = output;
  if (part.Content < 0)
    part.Content = content;
  if (part.Item.isEmpty())
    part.Item = item;
  if ((output >= 0 && part.Output != output) ||
      (content >= 0 && part.Content != content) ||
      (!item.isEmpty() && part.Item != item))
    return false;
  const auto value = text.toString();
  if (part.Done)
    return done && value == part.Value;
  if (done) {
    if (!value.startsWith(part.Value))
      return false;
    DecodedBytes += value.mid(part.Value.size()).toUtf8().size();
    if (DecodedBytes > model_limits::kMaxResponseBytes)
      return exceed(model_limits::kMaxResponseBytes);
    part.Value = value;
    part.Done = true;
  } else {
    part.Value += value;
  }
  return true;
}

bool ProviderCodec::matchesPublicText(const QJsonObject &response) {
  const bool incomplete = response["status"] == "incomplete";
  if (!incomplete && IncompleteItem)
    return false;
  auto decoded = DecodedBytes;
  qsizetype next = 0;
  bool call = false;
  const auto output = response["output"].toArray();
  for (qsizetype i = 0; i < output.size(); ++i) {
    const auto item = output.at(i).toObject();
    if (item["type"] == "function_call") {
      if (!incomplete && item.contains("status") &&
          item["status"] != "completed")
        return false;
      call = true;
    }
    if (item["type"] != "message")
      continue;
    if (!validMessage(item, incomplete))
      return false;
    const auto content = item["content"].toArray();
    for (qsizetype j = 0; j < content.size(); ++j) {
      const auto block = content.at(j).toObject();
      if (block["type"] != "output_text")
        continue;
      const auto text = block["text"].toString();
      const auto seen = next < Parts.size() ? Parts.at(next).Value.size() : 0;
      if (text.size() > seen) {
        decoded += text.mid(seen).toUtf8().size();
        if (decoded > model_limits::kMaxResponseBytes)
          return exceed(model_limits::kMaxResponseBytes);
      }
      if (next == Parts.size())
        continue;
      const auto &part = Parts.at(next++);
      // A gateway may deliver the last suffix only in the terminal copy.
      // Once a part is sealed its entire value must agree, not just a prefix.
      if ((part.Output >= 0 && i != part.Output) ||
          (part.Content >= 0 && j != part.Content) ||
          (!part.Item.isEmpty() && item.contains("id") &&
           item["id"] != part.Item) ||
          (part.Done || next < Parts.size() ? text != part.Value
                                            : !text.startsWith(part.Value)))
        return false;
    }
  }
  // A length stop may omit the unfinished draft. A native tool turn can
  // have unnumbered progress prose but no final message at all.
  if (next == Parts.size())
    return true;
  const bool progress = call && LastSequence < 0 && Parts.size() == 1 &&
                        Parts.first().Output < 0 && Parts.first().Content < 0 &&
                        Parts.first().Item.isEmpty() && !Parts.first().Done;
  return !next && (incomplete || progress);
}

bool ProviderCodec::event(const QByteArray &data,
                          const std::function<void(QString)> &delta) {
  if (data == "[DONE]") {
    if (Protocol == ModelProtocol::ChatCompletions && !StopReason.isEmpty())
      Completed = true;
    // Compatible gateways can append this marker after a protocol completion
    // event. It cannot replace that event in Responses or Messages.
    if (!Completed) {
      Error = Text::tr("Unexpected stream terminator.");
      InterruptedChat = Protocol == ModelProtocol::ChatCompletions;
    }
    return Error.isEmpty();
  }
  QJsonParseError parse;
  const auto document = QJsonDocument::fromJson(data, &parse);
  if (parse.error != QJsonParseError::NoError || !document.isObject()) {
    Error = Text::tr("Malformed model stream JSON.");
    MalformedResponse = plainTextStream();
    return false;
  }
  const auto obj = document.object();
  const QString type = obj["type"].toString();
  if (Protocol == ModelProtocol::Responses &&
      (LastSequence >= 0 || obj.contains("sequence_number"))) {
    // Numbering is scoped to one HTTP response. Gateways may omit it
    // entirely. Never deduplicate text by value: repeated words are valid.
    const auto n = obj["sequence_number"].toInteger(-1);
    if (n < 0 || (LastSequence < 0 && ProgressEvents) ||
        (LastSequence >= 0 && (n <= LastSequence || n - LastSequence != 1)))
      return inconsistentStream();
    LastSequence = n;
  }
  // A Chat gateway can report prompt filtering before it assigns the
  // response ID. This preamble carries no choice and is not progress.
  if (Protocol == ModelProtocol::ChatCompletions && StreamId.isEmpty() &&
      !started() && obj["id"] == "" && obj["choices"] == QJsonArray{} &&
      obj["prompt_filter_results"].isArray() && !obj.contains("error") &&
      !obj.contains("usage"))
    return true;
  // Bind only response identities, not event, message item or tool IDs.
  // Compatible gateways can omit metadata on any subset of chunks.
  const auto envelope =
      Protocol == ModelProtocol::Responses  ? obj["response"].toObject()
      : Protocol == ModelProtocol::Messages ? obj["message"].toObject()
                                            : obj;
  const auto bindId = [this](const QJsonValue &value) {
    if (value.isUndefined() || value.isNull())
      return true;
    const auto id = value.toString();
    if (id.isEmpty() || (!StreamId.isEmpty() && StreamId != id))
      return false;
    StreamId = id;
    return true;
  };
  if (!bindId(envelope["id"]) ||
      (Protocol == ModelProtocol::Responses && !bindId(obj["response_id"])))
    return inconsistentStream("response identity");
  const auto model = envelope["model"].toString();
  if (!model.isEmpty()) {
    // A service may resolve an alias during the stream. Keep the reply,
    // but don't present the stream as a single verified model revision.
    ModelChanged |= !StreamModel.isEmpty() && StreamModel != model;
    StreamModel = model;
  }
  if (Protocol == ModelProtocol::Responses) {
    if (type == "response.completed" || type == "response.incomplete" ||
        type == "response.failed") {
      const auto response = obj["response"].toObject();
      Usage = response["usage"].toObject();
      if (type != "response." + response["status"].toString() ||
          (type == "response.completed" &&
           response["incomplete_details"].isObject()) ||
          (type != "response.failed" && response.contains("error") &&
           !response["error"].isNull()))
        return inconsistentStream("terminal status");
      if (type != "response.failed" && !matchesPublicText(response))
        return inconsistentStream("terminal status, role or text");
    }
  }
  if (obj.contains("error")) {
    Final = obj;
    const auto error = obj["error"].toObject();
    Error = error["message"].toString(Text::tr("Model returned an error."));
    InterruptedChat = serviceInterruption(Protocol, error);
    ProviderFailed = true;
    return false;
  }
  if (Protocol == ModelProtocol::Responses) {
    // Some gateways omit an unfinished item from the terminal response.
    if (type == "response.function_call_arguments.delta" ||
        type == "response.custom_tool_call_input.delta" ||
        type == "response.refusal.delta" ||
        ((type == "response.output_item.added" ||
          type == "response.output_item.done") &&
         !textResponseItem(obj["item"].toObject())))
      NonTextOutput = true;
    // Count each decoded delta once, never the repeated done/terminal
    // snapshots. Check before retaining or publishing any public bytes.
    if (type.endsWith(".delta")) {
      const auto bytes = obj["delta"].toString().toUtf8().size();
      DecodedBytes += bytes;
      if (DecodedBytes > model_limits::kMaxResponseBytes)
        return exceed(model_limits::kMaxResponseBytes);
      if (bytes) {
        StreamedBytes += bytes;
        IdleBytes = 0;
        ++ProgressEvents;
      }
    }
    if (type == "response.output_text.delta") {
      if (!publicPart(obj, obj["delta"], false))
        return inconsistentStream("text delta");
      delta(obj["delta"].toString());
    } else if (type == "response.output_text.done" ||
               (type == "response.content_part.done" &&
                obj["part"].toObject()["type"] == "output_text")) {
      const auto text = type == "response.output_text.done"
                            ? obj["text"]
                            : obj["part"].toObject()["text"];
      if (!publicPart(obj, text, true))
        return inconsistentStream("text completion");
    } else if (type == "response.output_item.done" &&
               obj["item"].toObject()["type"] == "message") {
      const auto item = obj["item"].toObject();
      if (!validMessage(item, true))
        return inconsistentStream("message completion");
      IncompleteItem |= item["status"] == "incomplete";
      const auto content = item["content"].toArray();
      for (qsizetype j = 0; j < content.size(); ++j) {
        const auto part = content.at(j).toObject();
        if (part["type"] != "output_text")
          continue;
        const QJsonObject coordinates{{"item_id", item["id"]},
                                      {"output_index", obj["output_index"]},
                                      {"content_index", j}};
        if (!publicPart(coordinates, part["text"], true))
          return inconsistentStream("message text");
      }
    } else if (type == "response.completed") {
      Final = obj["response"].toObject();
      Completed = true;
    } else if (type == "response.failed" || type == "response.incomplete") {
      Final = obj["response"].toObject();
      Usage = Final["usage"].toObject();
      const auto reason =
          Final["incomplete_details"].toObject()["reason"].toString();
      if (type == "response.incomplete")
        StopReason = reason;
      else {
        ProviderFailed = true;
        InterruptedChat =
            serviceInterruption(Protocol, Final["error"].toObject());
      }
      Error = Final["error"].toObject()["message"].toString(
          Text::tr(
              "Model response incomplete (%1); no tool calls were executed.")
              .arg(reason));
    } else if (type == "error") {
      Final["error"] = obj;
      Error = obj["message"].toString(Text::tr("Model stream error."));
      InterruptedChat = serviceInterruption(Protocol, obj);
      ProviderFailed = true;
    }
    // Legitimate repeated snapshots can be several MiB each. They are
    // not empty traffic and never refresh the client's inference timer.
    if (type.endsWith(".done") &&
        (!obj["text"].toString().isEmpty() ||
         !obj["part"].toObject()["text"].toString().isEmpty() ||
         !obj["item"].toObject()["content"].toArray().isEmpty()))
      IdleBytes = 0;
  } else if (Protocol == ModelProtocol::ChatCompletions) {
    const auto choices = obj["choices"].toArray();
    if (obj.contains("choices") && !obj["choices"].isArray())
      return inconsistentStream("choices");
    if (const auto *reason = chatChoiceError(choices, ChoiceIndex, true))
      return inconsistentStream(reason);
    if (obj["usage"].isObject())
      Usage = obj["usage"].toObject();
    if (choices.isEmpty())
      return true;
    const auto choice = choices.first().toObject();
    const auto d = choice["delta"].toObject();
    const auto stop = choice["finish_reason"].toString();
    const auto calls = d["tool_calls"].toArray();
    // Keep an ambiguous terminal envelope from authorizing a replay.
    // A well-formed finish frame can have an empty delta.
    AmbiguousChat |= !choice["delta"].isObject() || d.contains("annotations") ||
                     d.contains("error") || choice.contains("message");
    const bool nonText = !textChatMessage(d) || choice.contains("error") ||
                         choice.contains("refusal");
    const auto text = d["content"].toString();
    const auto reasoning = d["reasoning_content"].toString();
    // A final choice can carry its last delta. After it, only metadata,
    // usage and an identical finish reason may precede [DONE].
    if (!StopReason.isEmpty() &&
        ((!stop.isEmpty() && stop != StopReason) || !text.isEmpty() ||
         !reasoning.isEmpty() || nonText))
      return inconsistentStream("data after finish_reason");
    if (!stop.isEmpty())
      StopReason = stop;
    NonTextOutput |= nonText;
    const auto bytes = text.toUtf8().size() + reasoning.toUtf8().size();
    // Charge the complete call records (including IDs and indices) but not
    // the repeated outer envelope. Check before retaining or emitting text.
    DecodedBytes += bytes;
    if (!calls.isEmpty())
      DecodedBytes +=
          QJsonDocument(calls).toJson(QJsonDocument::Compact).size();
    if (DecodedBytes > model_limits::kMaxResponseBytes)
      return exceed(model_limits::kMaxResponseBytes);
    StreamedBytes += bytes;
    if (bytes || !calls.isEmpty())
      ++ProgressEvents;
    Text += text;
    if (!text.isEmpty())
      delta(text);
    Reasoning += reasoning;
    for (const auto &value : calls) {
      const auto call = value.toObject();
      const int index = call["index"].toInt(-1);
      if (index < 0) {
        Error = Text::tr("Missing tool-call index.");
        return false;
      }
      auto &block = Blocks[index];
      for (const char *key : {"id", "type"})
        if (call.contains(key))
          block[key] = call[key];
      auto function = block["function"].toObject();
      const auto incoming = call["function"].toObject();
      for (const char *key : {"name", "arguments"})
        if (incoming[key].isString()) {
          StreamedBytes += incoming[key].toString().toUtf8().size();
          function[key] = function[key].toString() + incoming[key].toString();
        }
      block["function"] = function;
    }
  } else {
    const int index = obj["index"].toInt(-1);
    if (!StopReason.isEmpty() &&
        (type == "message_start" || type == "content_block_start" ||
         type == "content_block_delta"))
      return inconsistentStream("data after stop_reason");
    if (type == "message_start") {
      const auto message = obj["message"].toObject();
      Usage = message["usage"].toObject();
    } else if (type == "content_block_start") {
      if (index < 0 || Blocks.contains(index)) {
        Error = Text::tr("Invalid content block index.");
        return false;
      }
      Blocks[index] = obj["content_block"].toObject();
      for (const char *key : {"text", "thinking", "name"})
        StreamedBytes += Blocks[index].value(key).toString().toUtf8().size();
      if (Blocks[index]["type"] == "text")
        delta(Blocks[index]["text"].toString());
    } else if (type == "content_block_delta") {
      if (!Blocks.contains(index)) {
        Error = Text::tr("Delta precedes content block.");
        return false;
      }
      const auto d = obj["delta"].toObject();
      auto &block = Blocks[index];
      const auto kind = d["type"].toString();
      for (const char *key : {"text", "thinking", "partial_json"})
        StreamedBytes += d[key].toString().toUtf8().size();
      if (!d["text"].toString().isEmpty() ||
          !d["thinking"].toString().isEmpty() ||
          !d["partial_json"].toString().isEmpty() ||
          !d["signature"].toString().isEmpty())
        ++ProgressEvents;
      if (kind == "text_delta") {
        block["text"] = block["text"].toString() + d["text"].toString();
        delta(d["text"].toString());
      } else if (kind == "input_json_delta")
        Arguments[index] += d["partial_json"].toString();
      else if (kind == "thinking_delta")
        block["thinking"] =
            block["thinking"].toString() + d["thinking"].toString();
      else if (kind == "signature_delta")
        block["signature"] =
            block["signature"].toString() + d["signature"].toString();
    } else if (type == "message_delta") {
      // A usage-only tail is not a new decision about the reply.
      const auto stop = obj["delta"].toObject()["stop_reason"].toString();
      if (!stop.isEmpty()) {
        if (!StopReason.isEmpty() && stop != StopReason)
          return inconsistentStream("conflicting stop_reason");
        StopReason = stop;
      }
      const auto usage = obj["usage"].toObject();
      for (auto it = usage.begin(); it != usage.end(); ++it)
        Usage[it.key()] = it.value();
    } else if (type == "message_stop")
      Completed = true;
  }
  return Error.isEmpty();
}

bool ProviderCodec::plainTextStream() const {
  if (NonTextOutput)
    return false;
  if (Protocol == ModelProtocol::ChatCompletions)
    return StopReason.isEmpty() || StopReason == "stop" ||
           StopReason == "length";
  if (Protocol == ModelProtocol::Messages)
    for (const auto &block : Blocks)
      if (!textMessageBlock(block))
        return false;
  return true;
}

ModelTurn ProviderCodec::finish(bool streaming, const QByteArray &body) {
  if (!Error.isEmpty()) {
    ModelTurn r;
    r.ReportedModel = Final["model"].toString(StreamModel);
    r.ReportedModelChanged = ModelChanged;
    r.Error = Error;
    r.MalformedResponse = MalformedResponse;
    r.ContextExceeded = !NonTextOutput && !ProgressEvents &&
                        contextExceeded(Final["error"].toObject());
    r.OutputLimited = Protocol == ModelProtocol::Responses &&
                      StopReason == "max_output_tokens";
    if (r.OutputLimited)
      r.ProviderStop = StopReason;
    r.Rejected = StopReason == "content_filter" ||
                 providerRejection(Final["error"].toObject());
    r.Usage = Usage;
    r.Output = Final["output"].toArray();
    r.TextOnly = (r.OutputLimited || InterruptedChat) && plainTextStream();
    for (const auto &item : r.Output) {
      r.TextOnly &= textResponseItem(item.toObject());
      if (item.toObject()["type"] != "message")
        continue;
      for (const auto &part : item.toObject()["content"].toArray())
        if (part.toObject()["type"] == "output_text")
          r.Text += part.toObject()["text"].toString();
    }
    // The terminal output can contain calls or refusals not seen in deltas.
    if (InterruptedChat && r.TextOnly) {
      r.Interrupted = ModelTurn::Interruption::Stream;
      r.UnfinishedTextStream = true;
      r.UsageIncomplete = true;
    }
    return r;
  }
  if (!streaming) {
    QJsonParseError parse;
    const auto doc = QJsonDocument::fromJson(body, &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject()) {
      ModelTurn r;
      r.Error = Text::tr("Malformed model response JSON.");
      r.MalformedResponse = true;
      return r;
    }
    return decode(doc.object());
  }
  if (!Completed) {
    ModelTurn r;
    r.ReportedModel = StreamModel;
    r.ReportedModelChanged = ModelChanged;
    r.Error = Text::tr("Model stream ended without a completion event.");
    // Chat Completions can put all counters on the final choice, before
    // [DONE]. Keep the measurement without accepting an unfinished reply.
    r.Usage = Usage;
    r.UsageIncomplete = true;
    r.UnfinishedTextStream = plainTextStream();
    return r;
  }
  if (Protocol == ModelProtocol::Responses)
    return decode(Final);
  QJsonArray blocks;
  for (auto it = Blocks.begin(); it != Blocks.end(); ++it) {
    auto block = it.value();
    // Every tool_use block opens with "input": {} and an empty input delta;
    // a call without arguments may stream nothing more, so its input stays
    // the object the block opened with.
    if (Protocol == ModelProtocol::Messages && StopReason != "max_tokens" &&
        Arguments.contains(it.key()) &&
        !Arguments[it.key()].trimmed().isEmpty()) {
      const auto parsed = QJsonDocument::fromJson(Arguments[it.key()].toUtf8());
      if (!parsed.isObject()) {
        ModelTurn r;
        r.Error = Text::tr("Malformed tool input JSON.");
        r.Usage = Usage;
        r.InvalidToolArguments = StopReason == "tool_use";
        return r;
      }
      block["input"] = parsed.object();
    }
    blocks.append(block);
  }
  if (Protocol == ModelProtocol::Messages)
    return decode(
        {{"content", blocks}, {"stop_reason", StopReason}, {"usage", Usage}});
  QJsonObject message{{"role", "assistant"}, {"content", Text}};
  if (!Reasoning.isEmpty())
    message["reasoning_content"] = Reasoning;
  if (!blocks.isEmpty())
    message["tool_calls"] = blocks;
  return decode(
      {{"choices", QJsonArray{QJsonObject{{"message", message},
                                          {"finish_reason", StopReason}}}},
       {"usage", Usage}});
}

ModelTurn ProviderCodec::decode(const QJsonObject &object) {
  ModelTurn result;
  result.ReportedModel = object["model"].toString(StreamModel);
  result.ReportedModelChanged = ModelChanged;
  result.Usage = object["usage"].toObject();
  if (object.contains("error") && !object["error"].isNull()) {
    result.ContextExceeded = contextExceeded(object["error"].toObject());
    result.Rejected = providerRejection(object["error"].toObject());
    result.Error = object["error"].toObject()["message"].toString(
        Text::tr("Model request failed."));
    return result;
  }
  QJsonArray blocks;
  QString stop;
  bool answerEnvelope = false;
  result.TextOnly = !NonTextOutput;
  if (Protocol == ModelProtocol::Responses) {
    stop = object["status"].toString();
    // Validate the entire envelope before decoding any call, including
    // when the provider answered with a single JSON body instead of SSE.
    if ((stop == "completed" && object["incomplete_details"].isObject()) ||
        (!Completed && (stop == "completed" || stop == "incomplete") &&
         !matchesPublicText(object))) {
      result.Error = Text::tr("Inconsistent response status or message; no "
                              "tool calls were executed.");
      result.MalformedResponse = true;
      return result;
    }
    result.OutputLimited = stop == "incomplete" &&
                           object["incomplete_details"].toObject()["reason"] ==
                               "max_output_tokens";
    result.Rejected =
        object["incomplete_details"].toObject()["reason"] == "content_filter";
    if (stop != "completed")
      result.Error = Text::tr("Model response did not complete.");
    result.Output = object["output"].toArray();
    blocks = result.Output;
    answerEnvelope = stop == "completed" && object["output"].isArray();
  } else if (Protocol == ModelProtocol::Messages) {
    stop = object["stop_reason"].toString();
    result.OutputLimited = stop == "max_tokens";
    result.Rejected = stop == "refusal";
    if (stop != "end_turn" && stop != "tool_use" && stop != "stop_sequence")
      result.Error = Text::tr("Model stopped before completion: %1").arg(stop);
    blocks = object["content"].toArray();
    answerEnvelope = stop == "end_turn" && object["content"].isArray();
    result.Output = {QJsonObject{{"role", "assistant"}, {"content", blocks}}};
  } else {
    const auto choices = object["choices"].toArray();
    if (choices.isEmpty()) {
      result.Error = Text::tr("Missing model completion choice.");
      // An empty envelope carries neither a response to correct nor a
      // provider decision. A nonempty, unrecognized object still fails.
      if (object.isEmpty())
        result.Interrupted = ModelTurn::Interruption::EmptyEnvelope;
      result.TextOnly = false;
      result.MalformedResponse = object["choices"].isArray();
      // Only an explicit, bare empty choices array on a complete JSON
      // response. Unknown fields may carry a provider refusal or action.
      result.EmptyReply = result.MalformedResponse && object.size() == 1;
      return result;
    }
    const auto choice = choices[0].toObject();
    stop = choice["finish_reason"].toString();
    const auto refusal = choice["message"].toObject().value("refusal");
    result.Rejected = stop == "content_filter" ||
                      (!refusal.isUndefined() && !refusal.isNull());
    if (const auto *reason = chatChoiceError(choices, ChoiceIndex, false)) {
      result.Error =
          Text::tr(
              "Inconsistent chat completion (%1); no tool calls were executed.")
              .arg(reason);
      result.MalformedResponse = !result.Rejected;
      result.TextOnly = false;
      return result;
    }
    result.OutputLimited = stop == "length";
    if (stop == "aborted")
      result.Interrupted = ModelTurn::Interruption::Aborted;
    else if (stop == "insufficient_system_resource")
      result.Interrupted = ModelTurn::Interruption::Resources;
    if (stop != "stop" && stop != "tool_calls")
      result.Error = Text::tr("Model stopped before completion: %1").arg(stop);
    const auto message = choice["message"].toObject();
    const auto content = message["content"];
    answerEnvelope = stop == "stop" &&
                     (content.isString() || content.isNull()) &&
                     !message.contains("annotations") &&
                     !choice.contains("refusal") && !choice.contains("error");
    result.Text = message["content"].toString();
    result.Output = {message};
    blocks = message["tool_calls"].toArray();
    result.TextOnly &= textChatMessage(message);
    if (result.Interrupted == ModelTurn::Interruption::Resources)
      result.TextOnly &=
          !AmbiguousChat && message["role"] == "assistant" &&
          (content.isString() || content.isNull()) &&
          !message.contains("annotations") && !message.contains("error") &&
          !choice.contains("error") && !choice.contains("refusal") &&
          !choice.contains("delta");
  }
  // Keep known terminal codes, not arbitrary provider strings. For
  // Responses the incomplete status alone doesn't identify the cause.
  if (Protocol == ModelProtocol::Responses && stop == "incomplete")
    stop = object["incomplete_details"].toObject()["reason"].toString();
  if (stop == "completed" || stop == "max_output_tokens" ||
      stop == "end_turn" || stop == "stop_sequence" || stop == "tool_use" ||
      stop == "max_tokens" || stop == "refusal" || stop == "stop" ||
      stop == "tool_calls" || stop == "length" || stop == "content_filter" ||
      stop == "aborted" || stop == "insufficient_system_resource")
    result.ProviderStop = stop;
  // A length stop can carry public prose even without streaming. Never
  // parse, validate or dispatch any calls from that unfinished turn.
  if (!result.Error.isEmpty() && !result.OutputLimited)
    return result;
  QSet<QString> ids;
  for (const auto &value : blocks) {
    const auto block = value.toObject();
    const QString type = block["type"].toString();
    if (Protocol == ModelProtocol::Messages)
      result.TextOnly &= textMessageBlock(block);
    if (Protocol == ModelProtocol::Responses)
      result.TextOnly &= textResponseItem(block);
    if (Protocol == ModelProtocol::Messages && type == "text") {
      answerEnvelope &= block["text"].isString();
      result.Text += block["text"].toString();
    }
    if (Protocol == ModelProtocol::Responses && type == "message") {
      for (const auto &part : block["content"].toArray()) {
        if (part.toObject()["type"] == "output_text")
          result.Text += part.toObject()["text"].toString();
        if (part.toObject()["type"] == "refusal") {
          result.Rejected = true;
          result.Text += part.toObject()["refusal"].toString();
        }
      }
    }
    if (result.OutputLimited ||
        (type != "function_call" && type != "tool_use" && type != "function"))
      continue;
    ModelToolCall call;
    if (type == "tool_use") {
      call = {block["id"].toString(), block["name"].toString(),
              block["input"].toObject()};
      if (!block["input"].isObject()) {
        result.InvalidToolArguments = true;
        result.Error = Text::tr("Tool input is not an object.");
      }
    } else {
      const auto source =
          type == "function" ? block["function"].toObject() : block;
      const auto parsed =
          QJsonDocument::fromJson(source["arguments"].toString().toUtf8());
      if (!parsed.isObject()) {
        result.InvalidToolArguments = true;
        result.Error =
            Text::tr("Malformed tool arguments; no tools were executed.");
      }
      call = {block[type == "function" ? "id" : "call_id"].toString(),
              source["name"].toString(), parsed.object()};
    }
    if (call.Id.isEmpty() || call.Name.isEmpty() || ids.contains(call.Id)) {
      result.InvalidToolArguments = false;
      result.Error = Text::tr("Missing or duplicate tool-call identity.");
      result.Calls.clear();
      return result;
    }
    ids.insert(call.Id);
    result.Calls.append(call);
  }
  if ((stop == "tool_calls" || stop == "tool_use") && result.Calls.isEmpty())
    result.Error = Text::tr("Tool stop reason has no tool calls.");
  if (!result.Error.isEmpty())
    result.Calls.clear();
  result.EmptyReply = answerEnvelope && result.TextOnly &&
                      result.Error.isEmpty() && result.Calls.isEmpty() &&
                      result.Text.trimmed().isEmpty() &&
                      !object.contains("refusal");
  return result;
}
} // namespace neverd::harness
