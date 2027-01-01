"""Build and run the device uploader tests (#81) on the host."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

import boards
from host_cxx import CXX_STD

SOURCES = (
    "os_upload_sigv4.cpp",
    "os_upload_sts.cpp",
    "os_upload_policy.cpp",
    "os_upload_target.cpp",
    "os_upload_request.cpp",
    "os_upload_ledger.cpp",
    "os_upload_extent.cpp",
    "os_upload_status.cpp",
    "os_upload_sent.cpp",
    "os_upload_engine.cpp",
    "os_upload_planner.cpp",
    "os_upload_config.cpp",
    "os_upload_lifecycle.cpp",
)

# The provider name rule the gate and up.commit used before #287.
SPACE_TAB_RULE = (
    "[](std::string_view a, std::string_view b) {"
    " const auto t = [](std::string_view s) {"
    " while (!s.empty() && (s.front() == ' ' || s.front() == '\\t')) s.remove_prefix(1);"
    " while (!s.empty() && (s.back() == ' ' || s.back() == '\\t')) s.remove_suffix(1);"
    " return s; };"
    " const auto f = [](char c) { return text::is_upper(c) ? static_cast<char>(c - 'A' + 'a') : c; };"
    " a = t(a); b = t(b);"
    " return a.size() == b.size() && std::ranges::equal(a, b, {}, f, f); }")

# Each load bearing guard, broken one at a time. The tests must fail on every
# mutant (upload round decision 11). (name, file, text that occurs once, new).
MUTATIONS = (
    ("write the signing region for a generic target", "os_upload_target.cpp",
     "      f.region = region;\n", "      f.region = region.empty() ? target.region : region;\n"),
    ("allow http to any host", "os_upload_target.cpp",
     "(!target.allow_http_lan || !rfc1918_ipv4(r.endpoint.host)))",
     "(!target.allow_http_lan))"),
    ("allow http without the owner flag", "os_upload_target.cpp",
     "(!target.allow_http_lan || !rfc1918_ipv4(r.endpoint.host)))",
     "(!rfc1918_ipv4(r.endpoint.host)))"),
    ("transport sends http anywhere", "os_upload_target.cpp",
     "return scheme == Scheme::Https || rfc1918_ipv4(host);",
     "return scheme == Scheme::Https || !host.empty();"),
    ("accept a public octet range", "os_upload_target.cpp",
     "(a[0] == 172 && a[1] >= 16 && a[1] <= 31)", "(a[0] == 172)"),
    ("let a fixed host take an endpoint", "os_upload_target.cpp",
     "  if (!generic && !target.endpoint.empty())\n    return std::unexpected(TargetError::FixedEndpoint);\n",
     ""),
    ("let a fixed host take http_lan", "os_upload_target.cpp",
     "  if (!generic && target.allow_http_lan)\n    return std::unexpected(TargetError::HttpRefused);\n",
     ""),
    ("send a token on an s3 target", "os_upload_request.cpp",
     "if (token == params.keys.session_token.empty())",
     "if (token && params.keys.session_token.empty())"),
    ("README and AGENTS.md create only", "os_upload_policy.h",
     "return kind == ObjectKind::Parquet || kind == ObjectKind::Sidecar ||\n"
     "         kind == ObjectKind::CreateProbe;",
     "return kind != ObjectKind::Collection &&\n"
     "         kind != ObjectKind::OverwriteProbe;"),
    ("Collection create only", "os_upload_target.h",
     "return create_only(kind) ? target.precondition : Precondition::None;",
     "return create_only(kind) || kind == ObjectKind::Collection\n"
     "             ? target.precondition\n             : Precondition::None;"),
    ("Azure account with any byte", "os_upload_target.cpp",
     "         std::ranges::all_of(s, lower_alnum);\n}",
     "         !s.empty();\n}"),
    ("source.coop account with --", "os_upload_target.cpp",
     "product_ok(s) && s.find(\"--\") == std::string_view::npos;", "product_ok(s);"),
    ("source.coop account past 40", "os_upload_target.cpp",
     "s.size() <= kMaxScAccount &&\n         product_ok(s)", "product_ok(s)"),
    ("GCS virtual host", "os_upload_target.cpp",
     "      if (target.flavor == S3Flavor::Gcs ||\n", "      if (\n"),
    ("prefix with a dot segment", "os_upload_policy.cpp",
     'if (segment == "." || segment == "..")', 'if (segment == "..")'),
    ("prefix segments start with anything", "os_upload_target.cpp",
     "      if (!text::is_alnum(c))\n        return false;\n      segment_start = false;",
     "      segment_start = false;"),
    ("If-None-Match on GCS", "os_upload_target.cpp",
     "    if (gcs)\n      return Precondition::GenerationMatchZero;\n", ""),
    ("unsigned port in Host", "os_upload_request.cpp",
     "  signed_host.put(host_view);\n  if (port_ != 0 && port_ != 80 && port_ != 443) {",
     "  signed_host.put(host_view);\n  if (false) {"),
    ("SAS sp in any order", "os_upload_target.cpp",
     'sp.value != "w" && sp.value != "aw" && sp.value != "cw" &&\n      sp.value != "acw"',
     'sp.value.find(\'w\') == std::string_view::npos'),
    ("SAS for a blob or directory", "os_upload_target.cpp",
     '!sig.seen || sr.value != "c")', '!sig.seen || !sr.seen)'),
    ("user delegation SAS", "os_upload_target.cpp",
     'name == "srt" || name == "skoid")', 'name == "srt")'),
    ("SAS with a raw + or /", "os_upload_target.cpp",
     "               c == '+' || c == '/' || c == ':';", "               c == ':';"),
    ("SAS past 512 bytes", "os_upload_target.cpp",
     "if (sas.empty() || sas.size() > kMaxSas)", "if (sas.empty())"),
    ("SAS with a repeated name", "os_upload_target.cpp",
     "if (std::ranges::contains(seen, name) || name_count == names.size())",
     "if (name_count == names.size())"),
    ("SAS past its expiry", "os_upload_target.cpp",
     "(now_utc_s != 0 && *expires <= now_utc_s)", "(now_utc_s != 0 && *expires < 0)"),
    ("SAS over http", "os_upload_target.cpp",
     'if (spr.seen && spr.value != "https")', "if (false)"),
    ("key id with a space or control byte", "os_upload_sigv4.cpp",
     "return text::is_graph(c) && c != '/' && c != ',';",
     "return c != '/' && c != ',';"),
    ("key id with a /", "os_upload_sigv4.cpp",
     "return text::is_graph(c) && c != '/' && c != ',';",
     "return text::is_graph(c) && c != ',';"),
    ("key id with a ,", "os_upload_sigv4.cpp",
     "return text::is_graph(c) && c != '/' && c != ',';",
     "return text::is_graph(c) && c != '/';"),
    ("key id shorter than 3", "os_upload_sigv4.cpp",
     "return id.size() >= kMinKeyId && id.size() <= kMaxKeyId &&",
     "return id.size() >= kMinKeyId - 2 && id.size() <= kMaxKeyId &&"),
    ("Azure 409 as a failure", "os_upload_request.cpp",
     'if (status == 409 && error_code == "BlobAlreadyExists")', "if (false)"),
    ("add the STS offset", "os_upload_sts.cpp",
     "second - offset_s;", "second + offset_s;"),
    ("STS throttling stops", "os_upload_policy.cpp",
     'if (throttling_code(code) || code == "IDPCommunicationError")\n    return Outcome::Transient;',
     'if (code == "IDPCommunicationError")\n    return Outcome::Transient;'),
    # The engine (#144).
    ("upload another Thing's files", "os_upload_policy.cpp",
     "    if (!own_thing_file(c.name, in.own_thing))",
     "    if (false && !own_thing_file(c.name, in.own_thing))"),
    ("412 without a create only header counts as uploaded", "os_upload_status.cpp",
     "  if (create_only_sent &&", "  if ((create_only_sent || true) &&"),
    # The mirror rule before #287, trim space and tab alone (os_js_text.h).
    ("the gate trims space and tab alone", "os_upload_engine.cpp",
     "js::same_provider_name(", f"({SPACE_TAB_RULE})("),
    ("up.commit trims space and tab alone", "os_upload_config.cpp",
     "js::same_provider_name(", f"({SPACE_TAB_RULE})("),
    ("a stop class backs off", "os_upload_engine.cpp",
     "  if (stops(err)) {", "  if (err == ErrClass::Auth) {"),
    ("wait for the clock before the network", "os_upload_engine.cpp",
     "  if (!env.network_up)\n    return State::WaitNetwork;\n  if (!utc_trusted(env.clock))\n    return State::WaitClock;",
     "  if (!utc_trusted(env.clock))\n    return State::WaitClock;\n  if (!env.network_up)\n    return State::WaitNetwork;"),
    ("an expired SAS goes out", "os_upload_engine.cpp",
     "    if (!validate_sas(stored_.sas.view(), utc_s))", "    if (!validate_sas(stored_.sas.view(), utc_s * 0))"),
    ("no extent from a File Item", "os_upload_engine.cpp",
     "    if (kind == ObjectKind::Sidecar)\n      extent.feed(data);",
     "    if (false)\n      extent.feed(data);"),
    ("the Collection before its README", "os_upload_engine.cpp",
     "      {{ObjectKind::Readme, kReadmeFile},\n       {ObjectKind::Agents, kAgentsFile},\n       {ObjectKind::Collection, kCollectionFile}}};",
     "      {{ObjectKind::Collection, kCollectionFile},\n       {ObjectKind::Readme, kReadmeFile},\n       {ObjectKind::Agents, kAgentsFile}}};"),
    ("a refused create only header is not rejected", "os_upload_engine.cpp",
     'return status == 400 || status == 501 || code == "NotImplemented";',
     'return status == 599 && code == "NotImplemented";'),
    ("a moved flash file backs off", "os_upload_engine.cpp",
     "    if (body.error() == StorageError::Gone) {", "    if (false) {"),
    ("plan the flash copy over the card", "os_upload_planner.cpp",
     "        if (b_.sources[i] == Source::Card && same(b_.candidates[i].name))",
     "        if (b_.sources[i] == Source::Card && same(b_.candidates[i].name) && false)"),
    ("count recorded files as queued", "os_upload_planner.cpp",
     "if (!kind || c.bytes == 0 || ledger.contains(c.name))", "if (!kind || c.bytes == 0)"),
    # Names the store already has, and the slot in use (record 0007).
    ("every 412 is our own", "os_upload_engine.cpp",
     "ours = sent_known_ && sent_.matches(", "ours = true || sent_.matches("),
    ("a 412 ignores the remembered name", "os_upload_sent.h",
     "return view() == object && bytes",
     "return (view() == object || bytes == object_bytes) && bytes"),
    ("a 412 ignores the remembered CRC", "os_upload_sent.h",
     " && crc32 == object_crc32 &&", " && (crc32 | object_crc32) != 0 &&"),
    ("a new target keeps the remembered PUT", "os_upload_engine.cpp",
     "  if (sent_known_ && sent_.ledger != ledger_)\n    forget_put();\n", ""),
    ("any failed PUT is remembered", "os_upload_engine.cpp",
     "    result.maybe_stored = response.error().body_sent;", "    result.maybe_stored = true;"),
    ("no lost answer is remembered", "os_upload_engine.cpp",
     "    result.maybe_stored = response.error().body_sent;", "    result.maybe_stored = false;"),
    ("a refused PUT is remembered", "os_upload_engine.cpp",
     "                        response->status >= 500 &&\n", ""),
    ("a throttled PUT is remembered", "os_upload_engine.cpp",
     "                        response->status >= 500 &&\n                        verdict.err != ErrClass::Throttled;",
     "                        response->status >= 500;"),
    ("bytes that changed are remembered", "os_upload_engine.cpp",
     "  if (put_result.maybe_stored && as_hashed)", "  if (put_result.maybe_stored)"),
    ("a lost answer stays in RAM alone", "os_upload_engine.cpp",
     "  if (put_result.maybe_stored && as_hashed)\n    remember(object, put_result.crc, true);",
     "  if (put_result.maybe_stored && as_hashed)\n    remember(object, put_result.crc, false);"),
    ("a lost answer waits behind older files", "os_upload_engine.cpp",
     "sent_known_ ? sent_.view() : std::string_view{}",
     "std::string_view{}"),
    ("every uploaded file takes the place of a lost answer", "os_upload_engine.cpp",
     "  const bool taken = put_result.verdict == Verdict::Taken;\n",
     "  const bool taken = put_result.verdict == Verdict::Taken;\n"
     "  if (created)\n    remember(object, put_result.crc, false);\n"),
    ("a lost answer goes before the files are counted", "os_upload_planner.cpp",
     "census ? std::nullopt : day_of(first)",
     "day_of(first)"),
    ("a lost answer does not wait for the store", "os_upload_planner.cpp",
     "{.own_thing = own_thing, .wait_from = wait_from}",
     "{.own_thing = own_thing}"),
    ("a lost answer goes again with its line in the ledger", "os_upload_planner.cpp",
     "          lines_of(*loaded),\n",
     "          lines_of(Loaded{.files = loaded->files, .recorded = 0}),\n"),
    ("a lost answer of up.retry waits behind older files", "os_upload_planner.cpp",
     "          lines_of(*loaded),\n",
     "          DayLedger(buffers_.recorded.first(loaded->recorded),\n"
     "                    buffers_.taken.first(loaded->recorded), std::nullopt),\n"),
    ("the Item of a taken Parquet goes as a lost answer", "os_upload_planner.cpp",
     "      if (next && !next->read_only) {\n        ahead_ = true;\n        return offer(*next);",
     "      if (next) {\n        ahead_ = true;\n        NextObject sent = *next;\n        sent.read_only = false;\n        return offer(sent);"),
    ("a refusal before its turn ends the offer of older files", "os_upload_planner.cpp",
     "        ahead_ = true;\n", ""),
    ("every refusal of up.retry is offered again", "os_upload_planner.cpp",
     "  ahead_ = false;\n", ""),
    ("a lost answer refused without up.retry is not counted", "os_upload_planner.cpp",
     "if (later && ahead_ && offering_)", "if (later && ahead_)"),
    ("a lost answer refused after its turn is not counted", "os_upload_planner.cpp",
     "if (later && ahead_ &&", "if (entry.refused() && ahead_ &&"),
    ("a file refused before its turn leaves the queue", "os_upload_planner.cpp",
     "  if (later && ahead_ && offering_)\n    return;\n",
     "  if (later && ahead_ && offering_) {\n    --queued_;\n    return;\n  }\n"),
    ("every file is on the card", "os_upload_planner.cpp",
     "        object.source = buffers_.sources[i];\n",
     "        object.source = Source::Card;\n"),
    ("a failed ledger write stays in RAM alone", "os_upload_engine.cpp",
     "    if (created)\n      remember(object, put_result.crc, true);\n", ""),
    ("a restart never reads osup/put", "os_upload_engine.cpp",
     "    sent_known_ = sent_stored_ = sent_current_ = *loaded;", "    sent_stored_ = *loaded;"),
    ("osup/put stays after its ledger line", "os_upload_engine.cpp",
     "  if (sent_known_ && sent_.view() == object.view())\n    forget_put();\n", ""),
    ("the same lost answer writes NVS each time", "os_upload_engine.cpp",
     "sent_known_ && !sent_current_ && storage_", "sent_known_ && storage_"),
    ("unreadable NVS counts as no remembered PUT", "os_upload_engine.cpp",
     "    if (!loaded)\n      return std::unexpected(loaded.error());\n    sent_loaded_ = true;",
     "    if (!loaded)\n      return {};\n    sent_loaded_ = true;"),
    ("a taken file counts in done", "os_upload_engine.cpp",
     "    clear_backoff();\n    status_.last_err = env.utc_s;", "    succeed(0, env.utc_s);\n    status_.last_err = env.utc_s;"),
    ("a taken file leaves no error time", "os_upload_engine.cpp",
     "    clear_backoff();\n    status_.last_err = env.utc_s;", "    clear_backoff();"),
    ("a taken Item loses its extent", "os_upload_engine.cpp",
     "refused ? std::nullopt : put_result.extent", "refused || taken ? std::nullopt : put_result.extent"),
    ("the Item of a taken Parquet goes up", "os_upload_planner.cpp",
     "    object.read_only = next.read_only;\n", ""),
    ("the Item of a taken Parquet is never read", "os_upload_policy.cpp",
     "!ledger.contains(stem_parquet))\n      continue;",
     "(!ledger.contains(stem_parquet) || ledger.taken(stem_parquet)))\n      continue;"),
    ("a taken Item goes up again", "os_upload_policy.cpp",
     "(ledger.taken(stem_parquet) || ledger.taken(c.name))", "ledger.taken(stem_parquet)"),
    ("an Item that is only read waits for its slot", "os_upload_policy.cpp",
     "if (!read_only && file_waits(", "if (file_waits("),
    ("an old taken Item is never read", "os_upload_planner.cpp",
     "(settles ? 0 : kUnread)", "(settles ? 0 : 0)"),
    ("an old taken Item is read for ever", "os_upload_planner.cpp",
     "old = static_cast<std::uint8_t>((old & kTaken) | flags);", "old |= flags;"),
    ("a taken Item that is only read is queued", "os_upload_planner.cpp",
     "if (ledger.taken(parquet) || ledger.taken(c.name) ||", "if (ledger.taken(parquet) ||"),
    ("an Item that is only read lowers queued", "os_upload_planner.cpp",
     "  if (entry.unsent())\n    return;\n", ""),
    ("an Item that cannot be read is passed", "os_upload_engine.cpp",
     "    if (!recorded && recorded.error() != StorageError::Gone)\n      return storage_failed(recorded.error());\n", ""),
    ("an Item that moved backs off", "os_upload_engine.cpp",
     "!recorded && recorded.error() != StorageError::Gone", "!recorded"),
    ("a taken file brings no new Collection", "os_upload_engine.cpp",
     "      clear_backoff();\n      collection_due_ = collection_due_ || !object.refused;\n", "      clear_backoff();\n"),
    ("an Item without an extent is never settled", "os_upload_engine.cpp",
     "  const auto extent = scan.finish();\n", "  const auto extent = scan.finish();\n  if (!extent)\n    return {};\n"),
    ("the Item of a taken Parquet is queued", "os_upload_planner.cpp",
     "if (ledger.taken(parquet) || ledger", "if (ledger"),
    ("an Item without its Parquet waits", "os_upload_planner.cpp",
     "      if (!ledger.contains(parquet) &&\n", "      if (false && !ledger.contains(parquet) &&\n"),
    ("an Item of an empty Parquet waits", "os_upload_planner.cpp",
     "return other.bytes != 0 && other.name == parquet;", "return other.name == parquet;"),
    ("a taken Parquet leaves its Item in queued", "os_upload_planner.cpp",
     "const bool stays = entry.taken() || entry.refused();", "const bool stays = entry.refused();"),
    # A file the store never accepts (#340).
    ("any 400 is stepped over", "os_upload_policy.h",
     "status == 400 && error_code == kObjectNotAccepted;", "status == 400 && !error_code.empty();"),
    ("the code is enough without the status", "os_upload_policy.h",
     "status == 400 && error_code == kObjectNotAccepted;", "status >= 400 && error_code == kObjectNotAccepted;"),
    ("a refused document is stepped over", "os_upload_policy.h",
     "return (kind == ObjectKind::Parquet || kind == ObjectKind::Sidecar) &&\n         status", "return kind != ObjectKind::CreateProbe &&\n         status"),
    ("a refused Item stops the upload", "os_upload_policy.h",
     "return (kind == ObjectKind::Parquet || kind == ObjectKind::Sidecar) &&\n         status", "return kind == ObjectKind::Parquet &&\n         status"),
    ("the Item of a refused Parquet goes up", "os_upload_policy.cpp",
     "kind == ObjectKind::Sidecar && ledger.refused(stem_parquet);", "false && ledger.refused(stem_parquet);"),
    ("the Item of a refused Parquet is queued", "os_upload_planner.cpp",
     " ||\n          ledger.refused(parquet))\n", ")\n"),
    ("a refused Parquet leaves its Item in queued", "os_upload_planner.cpp",
     "const bool stays = entry.taken() || entry.refused();", "const bool stays = entry.taken();"),
    ("a restart forgets the refused count", "os_upload_planner.cpp",
     "      refused_ = census_refused_;\n", "      refused_ = 0;\n"),
    ("the Item of a refused file is read", "os_upload_engine.cpp",
     "  if (object.refused)\n", "  if (object.refused && chunk_.empty())\n"),
    ("a refusal with two codes counts", "os_upload_engine.cpp",
     "one_code && file_refused", "(one_code || true) && file_refused"),
    ("the range of a refused Item reaches the summary", "os_upload_engine.cpp",
     "refused ? std::nullopt : put_result.extent", "put_result.extent"),
    ("a refusal of damaged bytes is final", "os_upload_engine.cpp",
     "(created || refused) && !as_hashed", "created && !as_hashed"),
    ("a refused file is recorded as sent", "os_upload_engine.cpp",
     "refused ? kEtagRefused : put_result.etag", "put_result.etag"),
    ("a refused file counts in done", "os_upload_engine.cpp",
     "  if (taken || refused) {", "  if (taken) {"),
    ("a new target keeps the old refused count", "os_upload_engine.cpp",
     "    status_.refused = kQueuedUnknown;\n", ""),
    ("a refused file alone brings a new Collection", "os_upload_engine.cpp",
     "collection_due_ = collection_due_ || !object.refused;", "collection_due_ = true;"),
    ("a store etag reads as refused", "os_upload_ledger.cpp",
     " || etag == kEtagRefused;", ";"),
    ("up.retry does not offer refused files", "os_upload_engine.cpp",
     "    offer_refused_ = true;\n", ""),
    ("refused files are offered by every plan", "os_upload_engine.cpp",
     "  offer_refused_ = false;\n", ""),
    ("one more offer asks the same file for ever", "os_upload_planner.cpp",
     "    offered_size_ = stem.size();\n", ""),
    ("the Item of a file that went up after all stays", "os_upload_planner.cpp",
     "            buffers_.taken[i] = kUnread;\n", ""),
    ("a refused line wins over a later one", "os_upload_planner.cpp",
     "      old = static_cast<std::uint8_t>((old & kTaken) | flags);\n", ""),
    ("the Item of a file that went up after all is not queued", "os_upload_planner.cpp",
     "        gone = 0;\n", "        gone = 1;\n"),
    ("a second refusal takes the Item out of queued again", "os_upload_planner.cpp",
     "if (stays && !line)", "if (stays)"),
    ("an Item with a line joins queued with any Parquet", "os_upload_planner.cpp",
     "!stays && line && has_refused_line(entry.name)", "!stays && line"),
    ("the refusal of an Item that waits is no line", "os_upload_planner.cpp",
     "if ((old & kOpen) == 0)\n", "if ((old & kOpen) == 0 || entry->refused())\n"),
    ("a reset keeps the lines of another card", "os_upload_planner.cpp",
     "  day_lines_ = 0;\n}", "}"),
    ("a retry without a refused file walks all days", "os_upload_planner.cpp",
     "offer_refused && refused_ != 0", "offer_refused"),
    ("a restart forgets the taken count", "os_upload_planner.cpp",
     "      taken_ = census_taken_;\n", "      taken_ = 0;\n"),
    # The Collection names the mobility of its latest file.
    ("an uploaded Item is not the latest one", "os_upload_planner.cpp",
     "  if (entry.extent)\n    note_latest(entry.name, *entry.extent);\n", ""),
    ("a restart forgets the latest Item", "os_upload_planner.cpp",
     "      note_latest(entry->name, *entry->extent);\n", ""),
    ("a late file of an earlier window is the latest", "os_upload_planner.cpp",
     "      if (order < latest_order_)\n        return;\n", ""),
    ("an earlier end wins in one window", "os_upload_planner.cpp",
     "extent.end_us < latest_end_us_", "extent.end_us > latest_end_us_"),
    ("the first name wins a tie", "os_upload_planner.cpp",
     "item <= latest_item()", "item >= latest_item()"),
    ("another destination keeps the latest Item", "os_upload_planner.cpp",
     "  latest_size_ = 0;\n", ""),
    ("an Item on flash has no mobility", "os_upload_planner.cpp",
     "  for (const Source source : {Source::Card, Source::Flash}) {\n    ExtentScan", "  for (const Source source : {Source::Card}) {\n    ExtentScan"),
    ("a cut Item names a mobility", "os_upload_planner.cpp",
     "    if (got && scan.finish())\n", "    static_cast<void>(scan.finish());\n    if (got)\n"),
    ("a nested mobility counts", "os_upload_extent.cpp",
     "  if (in_object && level == 1 && key1_ == Key::Properties &&\n      key2_ == Key::Mobility) {", "  if (in_object && key1_ == Key::Properties &&\n      key2_ == Key::Mobility) {"),
    ("upload a file of the slot in use", "os_upload_policy.cpp",
     "|| slot_in_use(file, utc_s);", "|| (false && slot_in_use(file, utc_s));"),
    ("only slots before this one go up", "os_upload_policy.cpp",
     "file.hour * 60 + file.minute == slot;", "file.hour * 60 + file.minute >= slot;"),
    ("a file that waited is forgotten", "os_upload_planner.cpp",
     "    cursor_ = held_day_;\n", "    cursor_ = UINT32_MAX;\n"),
    ("a waiting file is not queued", "os_upload_planner.cpp",
     "    queued_ = held_;\n", "    queued_ = 0;\n"),
    ("midnight forgets the day before", "os_upload_planner.cpp",
     "      held_day_ = std::min(held_day_, d.order());", "      held_day_ = d.order();"),
    ("a cached Collection", "os_upload_target.h",
     "    return kCacheRewritten;\n", "    return {};\n"),
    ("immutable without the create only header", "os_upload_target.h",
     "    return precondition_for(target, kind) != Precondition::None &&\n                   sends_content_md5", "    return sends_content_md5"),
    ("immutable on source.coop", "os_upload_target.h",
     " &&\n                   sends_content_md5(target)\n", "\n"),
    ("immutable on Backblaze B2", "os_upload_target.h",
     "                   sends_content_md5(target)\n", "                   target.kind != TargetKind::SourceCoop\n"),
    ("an old store code beside a new error", "os_upload_engine.cpp",
     "  reload();\n  reply_code_.clear();\n", "  reload();\n"),
    ("immutable in a shared cache", "os_upload_target.h",
     '"max-age=31536000, immutable"', '"public, max-age=31536000, immutable"'),
    ("Content-MD5 to source.coop", "os_upload_target.cpp",
     "  return target.kind != TargetKind::SourceCoop &&\n         !(target.kind", "  return !(target.kind"),
    ("Content-MD5 to Backblaze B2", "os_upload_target.cpp",
     "           target.flavor == S3Flavor::Generic &&\n           backblaze(target.endpoint.host));",
     "           target.flavor == S3Flavor::Generic && false);"),
    ("Content-MD5 without a signature", "os_upload_request.cpp",
     '    sign("content-md5", params.content_md5);', '    add("content-md5", params.content_md5);'),
    ("Azure without Content-MD5", "os_upload_request.cpp",
     '    add("content-md5", params.content_md5);', '    static_cast<void>(0);'),
    ("a request without its Content-MD5", "os_upload_request.cpp",
     "  if (sends_content_md5(target) &&\n", "  if (false && sends_content_md5(target) &&\n"),
    ("an MD5 that misses the body", "os_upload_engine.cpp",
     "      md5_.update(data);\n", "      md5_.update(data.first(0));\n"),
    ("an MD5 that goes on from the last file", "os_upload_engine.cpp",
     "  md5_.begin();\n", "  static bool begun = false;\n  if (!std::exchange(begun, true))\n    md5_.begin();\n"),
    ("a damaged transfer stops the uploader", "os_upload_status.cpp",
     "  if (digest_mismatch(code))\n    return failed(Io);\n", ""),
    ("a malformed digest is tried for ever", "os_upload_policy.cpp",
     'return code == "BadDigest" ||', 'return code == "BadDigest" || code == "InvalidDigest" ||'),
    ("a digest error blames the create only header", "os_upload_engine.cpp",
     ' || code == "InvalidDigest" ||\n      code == "InvalidMd5")', ")"),
    ("Cache-Control without a signature", "os_upload_request.cpp",
     '    sign("cache-control", cache);\n', '    add("cache-control", cache);\n'),
    ("a store etag reads as taken", "os_upload_ledger.cpp",
     "etag == kEtagExists || etag == kEtagTaken ||\n", "etag == kEtagExists ||\n"),
    ("a store etag reads as an Item that was not sent", "os_upload_ledger.cpp",
     "etag == kEtagUnsent || etag", "etag"),
    ("a damaged osup/put is trusted", "os_upload_sent.cpp",
     "      sync::get_u32(data.data() + kSealAt) !=\n          seal(data.first(kSealAt), own_thing))", "      false)"),
    ("osup/put of another Thing is trusted", "os_upload_sent.cpp",
     "  for (const char c : thing) {", "  for (const char c : thing.substr(0, 0)) {"),
    ("osup/put with a packed name that is none", "os_upload_sent.cpp",
     "  if (!again || again->object != object)", "  if (!again)"),
    ("a remembered PUT forgets Parquet or Item", "os_upload_sent.cpp",
     "*kind == ObjectKind::Sidecar ? 1 : 0;", "0;"),
    ("a remembered size past 4 GiB is cut", "os_upload_sent.cpp",
     "!packed || put.bytes > UINT32_MAX", "!packed"),
    ("the census counts a day of taken files twice", "os_upload_planner.cpp",
     "    if (d.order() >= census_taken_from_) {", "    if (true) {"),
    ("a walk that goes back counts waiting files twice", "os_upload_planner.cpp",
     "    held_ = held_by_store_ = 0;\n  }\n  // A census still", "  }\n  // A census still"),
    ("a walk that goes back skips the first day that waits", "os_upload_planner.cpp",
     "    cursor_ = std::min(d.order(), held_day_);", "    cursor_ = d.order();"),
    ("a new target keeps the old taken count", "os_upload_engine.cpp",
     "    status_.taken = kQueuedUnknown;\n", ""),
    # The STS request buffer lives in the Engine (#145).
    ("the API key stays in the STS buffer", "os_upload_engine.cpp",
     "                                  response_);\n  text::secure_zero(sts_body_);", "                                  response_);"),
    ("park() leaves the STS request in memory", "os_upload_engine.cpp",
     "  text::secure_zero(response_);\n  text::secure_zero(sts_body_);\n}", "  text::secure_zero(response_);\n}"),
    ("the Collection goes while files wait for a put", "os_upload_engine.cpp",
     "  if (const auto put_file = run(env))\n    return *put_file;", "  if (const auto put_file = run(env); put_file && put_file->attempted)\n    return *put_file;"),
    # #281 review.
    ("a day ledger of 64 KiB", "os_upload_planner.h",
     "inline constexpr std::size_t kDayLedgerBytes = kMaxDayFiles * kLedgerLineMax;",
     "inline constexpr std::size_t kDayLedgerBytes = 64 * 1024;"),
    ("drop the Collection after a render without memory", "os_upload_engine.cpp",
     "      if (rendered.error() == RenderError::Unavailable) {", "      if (false) {"),
    ("a bare bucket glob ends in /", "os_upload_target.cpp",
     "  if (*folder == 0)\n    return GlobLocation", "  if (false)\n    return GlobLocation"),
    # The up. config keys (#144).
    ("a secret over LAN or serial", "os_upload_config.cpp",
     "  if (secret && caller.origin != Origin::Ble)", "  if (false)"),
    ("a secret over an open BLE link", "os_upload_config.cpp",
     "  if (secret && !caller.authenticated)", "  if (false)"),
    ("another link edits the draft", "os_upload_config.cpp",
     "  if (draft_open_ && !owns)\n    return {.code = Code::Busy",
     "  if (false)\n    return {.code = Code::Busy"),
    ("a draft outlives its link", "os_upload_config.cpp",
     "(mono_us - last_us_ >= kDraftIdleUs || !host_.link_open(owner_)))",
     "(mono_us - last_us_ >= kDraftIdleUs))"),
    ("a source.coop key without its checksum", "os_upload_config.cpp",
     "  return std::string_view(digits.data(), digits.size()) == check;",
     "  return true;"),
    ("a secret of 7 bytes", "os_upload_config.cpp",
     "  return v.size() >= kMinSecret && v.size() <= kSecretKeyMax &&",
     "  return v.size() >= kMinSecret - 1 && v.size() <= kSecretKeyMax &&"),
    ("a third CA block", "os_upload_config.cpp",
     "++blocks > kMaxCaBlocks)", "++blocks > kMaxCaBlocks + 1)"),
    ("a mirror without source_url", "os_upload_config.cpp",
     "  if (at_commit && p.host_name.size != 0 && p.source_url.size == 0) {",
     "  if (false) {"),
    ("boot keeps unnamed slots", "os_upload_config.cpp",
     "    (void)erase_unnamed(committed_);\n  return !unsure_;",
     "    (void)0;\n  return !unsure_;"),
    ("boot erases beside a slot that fails its CRC", "os_upload_config.cpp",
     "(committed_.plain.kind == Kind::None || (complete_ && ca_ok_)))",
     "(true))"),
    ("a commit picks slots with cfg unknown", "os_upload_config.cpp",
     "  if (writes && unsure_ && !read_stored())", "  if (writes && false)"),
    ("an unreadable recovery read leaves cfg known", "os_upload_config.cpp",
     "  if (!back) {\n    unsure_ = true;", "  if (!back) {\n    unsure_ = false;"),
    ("forget hides a slot it could not erase", "os_upload_config.cpp",
     "  if (!erased)\n    return invalid(\"nvs\");",
     "  if (!erased && false)\n    return invalid(\"nvs\");"),
    ("the same commit leaves an incomplete target", "os_upload_config.cpp",
     "    if (!complete_ || !ca_ok_) {", "    if (false) {"),
    ("a PEM header with no line break", "os_upload_config.cpp",
     "    if (!rest.starts_with('\\n'))\n      return bad;\n    rest.remove_prefix(1);\n", ""),
    ("a PEM body accepts a space inside a line", "os_upload_config.cpp",
     "    if (spaces)\n      return std::unexpected(StoreError::Io);\n",
     "    if (spaces && false)\n      return std::unexpected(StoreError::Io);\n"),
    ("a PEM body accepts a tab", "os_upload_config.cpp",
     "    if (in[i] == '\\n')\n      continue;\n",
     "    if (in[i] == '\\n' || in[i] == '\\t')\n      continue;\n"),
    ("a PEM body accepts a bare CR", "os_upload_config.cpp",
     "    if (in[i] == '\\r' && i + 1 < in.size() && in[i + 1] == '\\n') {",
     "    if (in[i] == '\\r') {\n      continue;\n    }\n    if (false) {"),
    ("a PEM body refuses CRLF", "os_upload_config.cpp",
     "    if (in[i] == '\\r' && i + 1 < in.size() && in[i + 1] == '\\n') {",
     "    if (false) {"),
    ("a PEM body refuses spaces before a line end", "os_upload_config.cpp",
     "    while (i < in.size() && in[i] == ' ') {", "    while (false) {"),
    ("a PEM body refuses stray low bits", "os_upload_config.cpp",
     "  if (count % 4 != 0)\n    return std::unexpected(StoreError::Io);\n  return used;",
     "  if (count % 4 != 0 || (acc & ((1U << bits) - 1U)) != 0)\n"
     "    return std::unexpected(StoreError::Io);\n  return used;"),
    ("a PEM body takes three '='", "os_upload_config.cpp",
     "      if (++equals > 2)", "      if (++equals > 3)"),
    ("the ledger id ignores the prefix", "os_upload_target.cpp",
     "  feed(target.prefix);\n  return", "  return"),
    ("the ledger id ignores the bucket", "os_upload_target.cpp",
     "  feed(target.bucket);\n", ""),
    # verify-284 review.
    ("the engine keys its reload on gen alone", "os_upload_engine.cpp",
     "const bool same = seen_ && generation == generation_ && reloads == reloads_;",
     "const bool same = seen_ && generation == generation_;"),
    ("a recheck leaves the reload counter", "os_upload_config.cpp",
     "  ++reloads_;\n  complete_ = false;", "  complete_ = false;"),
    ("an endpoint change over LAN keeps the keys", "os_upload_config.cpp",
     "      w.plain.endpoint.view() != committed_.plain.endpoint.view();",
     "      false;"),
    ("authenticated BLE drops the keys too", "os_upload_config.cpp",
     "                         caller.origin == Origin::Ble && caller.authenticated);",
     "                         false);"),
    ("dropped keys and up.on=1 in one request", "os_upload_config.cpp",
     "  if (drop_keys && turn_on.value_or(false))\n    return invalid(K::On);\n", ""),
    ("a BLE request judged by a newer link", "os_upload_config.h",
     "before == request && after == request;", "(before | request) != 0 && after == request;"),
    ("a BLE link that changed while read", "os_upload_config.h",
     "before == request && after == request;", "before == request && (after | request) != 0;"),
    # When the task runs (#297).
    ("the task runs with upload off", "os_upload_lifecycle.h",
     "return settings_.on && settings_.target == TargetState::Ready;",
     "return settings_.target == TargetState::Ready;"),
    ("the task runs without a complete target", "os_upload_lifecycle.h",
     "return settings_.on && settings_.target == TargetState::Ready;",
     "return settings_.on;"),
    ("a second task starts before the first is deleted", "os_upload_lifecycle.cpp",
     "  case Phase::Ended:\n    return Action::Reap;\n", "  case Phase::Ended:\n    break;\n"),
    ("the task ends with a test waiting", "os_upload_lifecycle.cpp",
     "return upload_wanted() || test_pending_;", "return upload_wanted();"),
    ("a failed start tries again at once", "os_upload_lifecycle.cpp",
     "  const bool held = failures_ > 0 && mono_ms < retry_at_ms_;",
     "  const bool held = false && mono_ms < retry_at_ms_;"),
    ("a failed start leaves the task running", "os_upload_lifecycle.cpp",
     "  phase_ = Phase::Idle;\n  if (test_pending_) {", "  if (test_pending_) {"),
    ("a failed start leaves the test running", "os_upload_lifecycle.cpp",
     "    test_pending_ = test_active_ = false;\n", "    test_pending_ = false;\n"),
    ("a failed start shows no state", "os_upload_lifecycle.cpp",
     "  out.state = State::Backoff;\n", ""),
    ("a running test reads idle", "os_upload_lifecycle.cpp",
     "  if (test_active_)\n    out.test =", "  if (test_pending_)\n    out.test ="),
    ("a turn drops a test asked for meanwhile", "os_upload_lifecycle.cpp",
     "  if (!test_pending_)\n    test_active_ = false;", "  test_active_ = test_pending_ = false;"),
    ("an ended task leaves its last state", "os_upload_lifecycle.cpp",
     "    status_.state = State::Off;\n", ""),
    ("a new commit keeps the start backoff", "os_upload_lifecycle.cpp",
     "    failures_ = 0;\n    if (phase_ != Phase::Running) {", "    if (phase_ != Phase::Running) {"),
    ("up.retry keeps the start backoff", "os_upload_lifecycle.cpp",
     "  retry_ = true;\n  failures_ = 0;", "  retry_ = true;"),
    ("a forget keeps the old error", "os_upload_lifecycle.cpp",
     "    if (phase_ != Phase::Running) {", "    if (false) {"),
    ("park() keeps the secrets", "os_upload_engine.cpp",
     "void Engine::park() {\n  wipe_secrets();", "void Engine::park() {"),
    ("park() never loads the target again", "os_upload_engine.cpp",
     "  loaded_ = false;\n  status_.state = State::Off;", "  status_.state = State::Off;"),
    ("a new task forgets a stop", "os_upload_engine.cpp",
     "  if (!same) {\n", "  {\n"),
    ("a forget that ends the task keeps the old error", "os_upload_lifecycle.cpp",
     "    if (turn_generation_ != settings_.generation ||", "    if (false &&"),
    ("up.on=0 alone clears the error", "os_upload_lifecycle.cpp",
     "    if (turn_generation_ != settings_.generation ||", "    if (true ||"),
    ("a reload that ends the task keeps the old error", "os_upload_lifecycle.cpp",
     "        turn_reloads_ != settings_.reloads) {", "        false) {"),
    ("a reload alone keeps the old error", "os_upload_lifecycle.cpp",
     "      settings.reloads != settings_.reloads) {", "      false) {"),
    ("a start backoff shows an old code", "os_upload_lifecycle.cpp",
     "  out.err = ErrClass::Io;\n  out.code.clear();", "  out.err = ErrClass::Io;"),
    ("a failed test backs off upload", "os_upload_lifecycle.cpp",
     "  if (!upload_wanted())\n    return;\n", ""),
    ("a failed test is forgotten when the task runs", "os_upload_lifecycle.cpp",
     "    status_.test = *lost_test_;", "    static_cast<void>(0);"),
    ("a failed test hides a newer one", "os_upload_lifecycle.cpp",
     "  if (turn_test_)\n    lost_test_.reset();\n", ""),
    ("a turn without a test drops the failed one", "os_upload_lifecycle.cpp",
     "  if (turn_test_)\n    lost_test_.reset();", "  lost_test_.reset();"),
    ("a failed start loses its time when the task runs", "os_upload_lifecycle.cpp",
     "    status_.last_err = start_err_;", "    static_cast<void>(0);"),
    ("a failed start hides a newer error", "os_upload_lifecycle.cpp",
     "  if (status.last_err != engine_err_)\n    start_err_ = 0;\n", ""),
    ("a failed start without a clock drops the known time", "os_upload_lifecycle.cpp",
     "  if (utc_s != 0)\n    status_.last_err", "  if (true)\n    status_.last_err"),
    ("park() leaves the state", "os_upload_engine.cpp",
     "  loaded_ = false;\n  status_.state = State::Off;", "  loaded_ = false;"),
    ("a start needs no free memory", "os_upload_lifecycle.h",
     "return free_bytes >= kStartFreeBytes;", "return free_bytes >= 0;"),
    ("a start may leave any block", "os_upload_lifecycle.h",
     "return largest_bytes >= kStartBlockBytes;", "return largest_bytes >= 0;"),
    ("park() keeps the source.coop session", "os_upload_engine.cpp",
     "  stored_.wipe();\n  creds_.wipe();\n  request_.wipe();", "  stored_.wipe();\n  request_.wipe();"),
    # The public endpoint of a generic target (#336).
    ("a public endpoint over http", "os_upload_target.cpp",
     " || e->scheme != Scheme::Https)\n    return false;", ")\n    return false;"),
    ("a public endpoint past 96 bytes", "os_upload_target.cpp",
     "!e || url.size() > kMaxPublicEndpoint ||", "!e ||"),
    ("a public endpoint with port 443", "os_upload_target.cpp",
     "  if (e->port == 0 && url.size() != kHttps.size() + e->host.size())\n    return false;\n", ""),
    ("a public endpoint of one label", "os_upload_target.cpp",
     "return dot != std::string_view::npos && text::is_lower(e->host[dot + 1]);",
     "return dot == std::string_view::npos || text::is_lower(e->host[dot + 1]);"),
    ("a public endpoint that is an IP address", "os_upload_target.cpp",
     "return dot != std::string_view::npos && text::is_lower(e->host[dot + 1]);",
     "return dot != std::string_view::npos;"),
    ("a public endpoint on a fixed host", "os_upload_target.cpp",
     "      (!generic || !public_endpoint_ok(target.public_endpoint)))",
     "      !public_endpoint_ok(target.public_endpoint))"),
    ("source.coop as public endpoint with no product", "os_upload_target.cpp",
     "      if (target.prefix.empty() &&\n          reads_at_source_coop(", "      if (false &&\n          reads_at_source_coop("),
    ("source.coop as endpoint with no product", "os_upload_target.cpp",
     "         endpoint.host == kSourceCoopHost;", "         false;"),
    ("a commit with source.coop and no product", "os_upload_config.cpp",
     "      (p.prefix.size == 0 &&\n       reads_at", "      (false &&\n       reads_at"),
    ("the documents name the upload endpoint", "os_upload_target.cpp",
     "    if (!target.public_endpoint.empty()) {\n      w.put(", "    if (false) {\n      w.put("),
    ("source.coop behind a gateway has the signing region", "os_upload_target.cpp",
     "    } else if (target.public_endpoint == kSourceCoopUrl) {", "    } else if (false) {"),
    ("source.coop as the endpoint has the title of source.coop", "os_upload_target.cpp",
     "    } else if (target.public_endpoint == kSourceCoopUrl) {",
     "    } else if (reads_at_source_coop(target.public_endpoint, target.endpoint)) {"),
    ("a new public endpoint starts a new ledger", "os_upload_target.cpp",
     "  feed(target.endpoint.host);\n", "  feed(target.endpoint.host);\n  feed(target.public_endpoint);\n"),
    ("up.public_endpoint takes any text", "os_upload_config.cpp",
     "value.empty() || public_endpoint_ok(value));", "true);"),
    ("up.public_endpoint for every kind", "os_upload_config.cpp",
     'K::PublicEndpoint, Use::S3Generic,', 'K::PublicEndpoint, Use::All,'),
    ("the commit skips a stored public endpoint", "os_upload_config.cpp",
     "    if (p.public_endpoint.size != 0 &&\n", "    if (false && p.public_endpoint.size != 0 &&\n"),
    ("the start reads cfg into the buffer from before the key", "os_upload_config.cpp",
     'const auto got = store_.get("cfg", cfg_read_);',
     'const auto got = store_.get("cfg", std::span(cfg_read_).first(689));'),
    ("a record without a public endpoint changes its bytes", "os_upload_config.cpp",
     "  const bool public_endpoint = p.public_endpoint.size != 0;",
     "  const bool public_endpoint = p.kind == Kind::S3;"),
    ("a public endpoint in the record of another flavour", "os_upload_config.cpp",
     "  if (public_endpoint && (p.kind != Kind::S3 || p.flavor != S3Flavor::Generic))\n    return false;\n", ""),
    ("an empty public endpoint in a record", "os_upload_config.cpp",
     "      if (p.public_endpoint.size == 0)\n        i.fail();\n", ""),
    ("the engine never sees the public endpoint", "os_upload_config.cpp",
     "      out.public_endpoint.set(p.public_endpoint.view()) &&\n", ""),
    ("the engine drops the public endpoint", "os_upload_engine.cpp",
     "          .public_endpoint = public_endpoint.view(),\n", ""),
    ("page 9 without the public endpoint", "os_upload_config.cpp",
     '    w.text("public_endpoint",\n           target ? p.public_endpoint.view() : std::string_view{});\n', ""),
    ("a target with a damaged CA is ready", "os_upload_config.cpp",
     "return complete_ ? TargetState::Ready", "return true ? TargetState::Ready"),
    ("any 400 at the first probe reads as a refused header", "os_upload_engine.cpp",
     "header_refused(create.err,", "header_refused(ErrClass::Rejected,"),
    ("any 400 at the second probe reads as a refused header", "os_upload_engine.cpp",
     "header_refused(again.err,", "header_refused(ErrClass::Rejected,"),
    ("a refused header on Azure is not seen", "os_upload_engine.cpp",
     "header_refused(create.err,", "target_.kind != TargetKind::AzureSas &&\n        header_refused(create.err,"),
    ("a refused header on Google is not seen", "os_upload_engine.cpp",
     "header_refused(again.err,", "target_.flavor != S3Flavor::Gcs &&\n               header_refused(again.err,"),
    ("a refused header after a new session is not seen", "os_upload_engine.cpp",
     "    if (result.verdict == Verdict::Refresh)\n      result =", "    if (result.verdict != Verdict::Created)\n      result ="),
    ("a refused session reads as a refused overwrite", "os_upload_engine.cpp",
     "if (over.answered && (status_.http == 401 || status_.http == 403))",
     "if (status_.http == 401 || status_.http == 403)"),
    ("a refused overwrite with a 401 is not seen", "os_upload_engine.cpp",
     "if (over.answered && (status_.http == 401 || status_.http == 403))", "if (over.answered && status_.http == 403)"),
    ("a refused overwrite on Azure is not seen", "os_upload_engine.cpp",
     "if (over.answered && (", "if (target_.kind != TargetKind::AzureSas && over.answered && ("),
    ("a refused overwrite on Google is not seen", "os_upload_engine.cpp",
     "if (over.answered && (", "if (target_.flavor != S3Flavor::Gcs && over.answered && ("),
    ("a refused overwrite on source.coop is not seen", "os_upload_engine.cpp",
     "if (over.answered && (", "if (target_.kind != TargetKind::SourceCoop && over.answered && ("),
    ("a refused overwrite after a new session is not seen", "os_upload_engine.cpp",
     "    if (result.verdict == Verdict::Refresh)\n      result =",
     "    result.answered = false;\n    if (result.verdict == Verdict::Refresh)\n      result ="),
    # A store that takes files only later.
    ("a wait for the store for a document or a probe", "os_upload_policy.cpp",
     "kind != ObjectKind::Parquet && kind != ObjectKind::Sidecar)\n    return std::nullopt;\n  if (status",
     "status == 0 && kind != ObjectKind::Parquet)\n    return std::nullopt;\n  if (status"),
    ("a damaged answer makes files wait", "os_upload_engine.cpp",
     "one_code && !response->truncated",
     "!response->truncated"),
    ("up.retry leaves files waiting", "os_upload_engine.cpp",
     "    stop_err_ = ErrClass::None;\n    end_file_wait();\n  }\n",
     "    stop_err_ = ErrClass::None;\n  }\n"),
    ("an older error stays while files wait", "os_upload_engine.cpp",
     "    // The store answered as it should, so no older error holds.\n    clear_backoff();\n",
     ""),
    ("a wait for the store of any status", "os_upload_policy.cpp",
     "if (status != 429 || code != kObjectTooEarly)",
     "if (status < 0 || code != kObjectTooEarly)"),
    ("a wait for the store of any code", "os_upload_policy.cpp",
     "if (status != 429 || code != kObjectTooEarly)",
     "if (status != 429 || code.empty())"),
    ("two times in one answer", "os_upload_policy.cpp",
     "open == std::string_view::npos || open != reply.rfind(kOpen)",
     "open == std::string_view::npos"),
    ("a time of another length", "os_upload_policy.cpp",
     "if (rest.find(kClose) != kTime)",
     "if (rest.find(kClose) == std::string_view::npos)"),
    ("a time that is over", "os_upload_policy.cpp",
     "!time || *time <= utc_s || ",
     "!time || "),
    ("a time that is now", "os_upload_policy.cpp",
     "*time <= utc_s",
     "*time < utc_s"),
    ("a time more than 3 days away", "os_upload_policy.cpp",
     " || *time - utc_s > kEarlyMaxSeconds)",
     ")"),
    ("a time of exactly 3 days is refused", "os_upload_policy.cpp",
     "*time - utc_s > kEarlyMaxSeconds",
     "*time - utc_s >= kEarlyMaxSeconds"),
    ("no random part in the wait", "os_upload_policy.h",
     "random % (kEarlySpreadMs + 1)",
     "random % 1"),
    ("the random part never has its full length", "os_upload_policy.h",
     "random % (kEarlySpreadMs + 1)",
     "random % kEarlySpreadMs"),
    ("files of the same 15 minutes go on", "os_upload_policy.cpp",
     "file.order() >= wait_from",
     "file.order() > wait_from"),
    ("the planner offers files the store does not take yet", "os_upload_policy.cpp",
     "!read_only && file_waits(a->time, in.utc_s, in.wait_from)",
     "!read_only && slot_in_use(a->time, in.utc_s)"),
    ("files that wait leave queued", "os_upload_planner.cpp",
     "Hold{.utc_s = utc_s, .wait_from = wait_from}",
     "Hold{.utc_s = utc_s}"),
    ("the walk opens every folder while files wait", "os_upload_planner.cpp",
     "      rest_from_ = wait_from;\n",
     "      rest_from_ = kNoWait;\n"),
    ("the walk rests while a file of the slot in use waits", "os_upload_planner.cpp",
     "held_ > 0 && held_ == held_by_store_",
     "held_ > 0"),
    ("a new file does not wake the walk", "os_upload_planner.cpp",
     "  rest_from_ = kNoWait;\n  if (d.order() < cursor_) {",
     "  if (d.order() < cursor_) {"),
    ("the walk goes on past a day whose wait ended", "os_upload_planner.cpp",
     "    cursor_ = std::min(cursor_, held_day_);\n",
     ""),
    ("a changed wait counts files twice", "os_upload_planner.cpp",
     "    held_day_ = UINT32_MAX;\n    held_ = held_by_store_ = 0;\n  }\n  if (rest_from_",
     "  }\n  if (rest_from_"),
    ("the walk rests after the wait", "os_upload_planner.cpp",
     "rest_from_ != kNoWait && rest_from_ == wait_from",
     "rest_from_ != kNoWait"),
    ("files wait for ever", "os_upload_engine.cpp",
     "  if (env.mono_ms >= files_until_ms_)\n    end_file_wait();\n",
     ""),
    ("files go one tick early", "os_upload_engine.cpp",
     "env.mono_ms >= files_until_ms_",
     "env.mono_ms + 1 >= files_until_ms_"),
    ("files wait for the store of an old target", "os_upload_engine.cpp",
     "    collection_due_ = true;\n    end_file_wait();\n",
     "    collection_due_ = true;\n"),
    ("README.md ends the backoff of the Collection", "os_upload_engine.cpp",
     "    succeed(rendered->size(), env.utc_s);\n  }\n",
     "    collection_policy_ = PolicyState{};\n    succeed(rendered->size(), env.utc_s);\n  }\n"),
    ("the backoff of the Collection never ends", "os_upload_engine.cpp",
     "  clear_backoff();\n  collection_policy_ = PolicyState{};\n",
     "  clear_backoff();\n"),
    ("a Collection with nothing to write keeps its backoff", "os_upload_engine.cpp",
     "      collection_policy_ = PolicyState{};\n      collection_due_ = false;\n",
     "      collection_due_ = false;\n"),
    ("a Collection that fails holds the files up", "os_upload_engine.cpp",
     "fail(collection_policy_, err, env);",
     "fail(policy_, err, env);"),
    ("the Collection is asked with every file", "os_upload_engine.cpp",
     "if (backing_off(collection_policy_, env.mono_ms)) {",
     "if (backing_off(policy_, env.mono_ms)) {"),
    ("the backoff of the Collection shows no error", "os_upload_engine.cpp",
     "      status_.err = collection_err_;\n",
     ""),
    ("the backoff of the Collection shows no code", "os_upload_engine.cpp",
     "      status_.code = collection_code_;\n",
     ""),
    ("a reply that was cut makes files wait", "os_upload_engine.cpp",
     "one_code && !response->truncated",
     "one_code"),
    ("a walk hides the backoff of the Collection", "os_upload_engine.cpp",
     "(status_.state != State::Backoff || collection_policy_.failures == 0)",
     "(status_.state != State::Backoff || policy_.failures == 0)"),
    ("up.retry keeps the backoff of the Collection", "os_upload_engine.cpp",
     "    offer_refused_ = true;\n    policy_ = collection_policy_ = PolicyState{};",
     "    offer_refused_ = true;\n    policy_ = PolicyState{};"),
    ("a new target keeps the backoff of the Collection", "os_upload_engine.cpp",
     "    reloads_ = reloads;\n    policy_ = collection_policy_ = PolicyState{};",
     "    reloads_ = reloads;\n    policy_ = PolicyState{};"),
    ("the backoff of a file never ends", "os_upload_engine.cpp",
     "  clear_backoff();\n  succeed(created",
     "  succeed(created"),
    ("page 11 names a time beside an error", "os_upload_status.cpp",
     "s.wait_until > 0 && s.err == ErrClass::None &&",
     "s.wait_until > 0 &&"),
    ("page 11 names a time without a file", "os_upload_status.cpp",
     "s.err == ErrClass::None && s.queued > 0 &&",
     "s.err == ErrClass::None &&"),
    ("page 11 names a time before the files are counted", "os_upload_status.cpp",
     "      s.queued != kQueuedUnknown &&\n",
     ""),
    ("page 11 names a time in every state", "os_upload_status.cpp",
     " &&\n      (s.state == State::Uploading || s.state == State::Idle)) {",
     ") {"),
)

# The golden upload targets of stac-opensensor, see tools/AGENTS.md "Update the
# stac-opensensor copies".
GOLDEN_TARGETS = Path("tools/stac_opensensor/fixtures/upload-targets.json")


def golden_lines(root: Path) -> str:
    """The golden targets for test_upload.cpp, one line of key=hex each. A
    public endpoint that is no text is left out, an up. key is always text."""
    golden = json.loads((root / GOLDEN_TARGETS).read_text(encoding="utf-8"))
    lines = []
    left_out = []
    for word in ("accepted", "refused"):
        for case in golden[word]:
            fields = {"thing": golden["thing"], **case["target"]}
            if not all(isinstance(value, str) for value in fields.values()):
                left_out.append(case["name"])
                continue
            if word == "accepted":
                scheme = case["storage_schemes"]["upload"]
                fields |= {"glob": case["partition_glob"], "https": case["https"],
                           **{f"scheme_{key}": value for key, value in scheme.items()}}
            lines.append(" ".join([word, *(f"{key}={value.encode().hex()}" for key, value in fields.items())]))
    if left_out != ["null", "a list"]:
        raise SystemExit(f"the golden targets {left_out} are no text, only null and a list were expected")
    return "\n".join(lines) + "\n"


# The footer thing.board slug in a board's telemetry_contract.h.
FOOTER_BOARD = re.compile(r'^constexpr const char \*kBoard = "([^"]*)";$', re.MULTILINE)


def footer_slugs(root: Path) -> list[str]:
    """Each board's footer slug, read from its contract and checked against board.json (#144)."""
    slugs = []
    for board in boards.boards(root):
        contract = root / board.app / "telemetry_contract.h"
        found = FOOTER_BOARD.findall(contract.read_text())
        if len(found) != 1:
            raise SystemExit(f"{contract}: expected one kBoard footer slug, found {len(found)}")
        if found[0] != board.slug:
            raise SystemExit(f"{contract}: kBoard {found[0]!r} is not the board.json slug {board.slug!r}")
        slugs.append(found[0])
    return slugs


# The transport refuses an unsafe header before esp_http_client sees it (#258).
HEADER_GUARD = re.compile(
    r"for \(const Header &header : request\.headers\) \{[\s\S]{0,400}?"
    r"if \(!text::header_safe\(header\.name, header\.value\) \|\|[\s\S]{0,300}?"
    r"esp_http_client_set_header\(client,[\s\S]{0,120}?"
    r"return fail\(TransportError::Body\);")


def check_header_guard(root: Path) -> None:
    relative = "firmware/common/upload/src/os_upload_device.cpp"
    source = (root / relative).read_text(encoding="utf-8")
    if len(HEADER_GUARD.findall(source)) != 1:
        raise SystemExit(f"FAIL {relative}: every header must pass "
                         "text::header_safe() before esp_http_client_set_header")
    if source.count("esp_http_client_set_header(") != 1:
        raise SystemExit(f"FAIL {relative}: one guarded set_header call only")


def check_no_url(root: Path) -> None:
    """No SAS reaches an esp_http_client log (#272 review).

    esp_http_client_set_url logs the whole URL when it cannot parse one, so
    the transport hands the client host, path and query apart and never a
    URL. A build with debug logs compiled in also prints every request line
    and header, so the transport keeps the HTTP_CLIENT tag at INFO there.
    """
    relative = "firmware/common/upload/src/os_upload_device.cpp"
    source = (root / relative).read_text(encoding="utf-8")
    for banned in ("config.url", "esp_http_client_set_url", "esp_http_client_get_url"):
        if banned in source:
            raise SystemExit(f"FAIL {relative}: {banned} would put the SAS in a log")
    for needed in ("config.host = scratch.host.data();", "config.query =",
                   'esp_log_level_set("HTTP_CLIENT", ESP_LOG_INFO);'):
        if source.count(needed) != 1:
            raise SystemExit(f"FAIL {relative}: expected one {needed}")


# The Collection builder takes every glob location an upload target makes.
GLOB_LIMIT = re.compile(r"static_assert\(kMaxGlobLocation == (\d+)\);")
STAC_PREFIX = re.compile(r"kMaxPrefixBytes = (\d+);")


def check_glob_fits_stac(root: Path) -> None:
    target = (root / "firmware/common/upload/src/os_upload_target.h").read_text(encoding="utf-8")
    stac = (root / "firmware/common/stac/src/os_stac_collection.h").read_text(encoding="utf-8")
    glob = GLOB_LIMIT.findall(target)
    prefix = STAC_PREFIX.findall(stac)
    if len(glob) != 1 or len(prefix) != 1:
        raise SystemExit("FAIL kMaxGlobLocation or stac kMaxPrefixBytes not found")
    if int(prefix[0]) < int(glob[0]):
        raise SystemExit(f"FAIL stac kMaxPrefixBytes {prefix[0]} is under the "
                         f"upload kMaxGlobLocation {glob[0]}")


# The device glue is not built on the host, so its guards are read from the
# source (verify-284 review).
GLUE_LINK = re.compile(
    r"const std::uint32_t before = ble::connection_generation\(\);\s*"
    r"const bool authenticated = ble::link\(\)\.authenticated;\s*"
    r"caller\.authenticated = conf::ble_link_authenticated\(\s*"
    r"request\.link_generation, before, authenticated,\s*"
    r"ble::connection_generation\(\),")
GLUE_CA_REMOVE = re.compile(
    r"bool ca_remove\(conf::Slot slot\) override \{[\s\S]{0,400}?"
    r"if \(!ca_available\(\)\)\s*return !kFlashVolume;")
# A census held while NVS could not be read is folded in by render(), so the
# adopt() call under the check is the guard, not the check alone (#285).
GLUE_RENDER_FOLD = re.compile(
    r"if \(held && held_ledger == context\.ledger\) \{\s*"
    r"const up::ItemExtent acc = \*held;\s*"
    r"held\.reset\(\);\s*"
    r"adopt\(acc, context\.ledger\);\s*\}")
# ESP-IDF FatFs vfs_fat_lseek passes a negative SEEK_END offset on a 0-byte
# file to f_lseek as unsigned 0xFFFFFFFF, expanding the ledger to 4 GiB (#297).
GLUE_APPEND_SIZE = re.compile(
    r"bool ok = std::fseek\(file, 0, SEEK_END\) == 0;\s*"
    r"const long size = ok \? std::ftell\(file\) : -1L;\s*"
    r"if \(size < 0\)\s*ok = false;\s*"
    r"if \(ok && size > 0\) \{\s*"
    r"ok = std::fseek\(file, size - 1, SEEK_SET\) == 0;")
# The file has a byte, so any EOF from fgetc on it is a read error, and
# append() writes nothing rather than skip the torn tail newline.
GLUE_APPEND_READ_ERROR = re.compile(
    r"const int last = ok \? std::fgetc\(file\) : EOF;\s*(?://[^\n]*\n\s*)*"
    r"if \(last == EOF\)\s*ok = false;")
# The device side of the remembered PUT and the slot in use (record 0007).
GLUE_NAMES = (
    ("firmware/common/upload/src/os_upload_engine.cpp", re.compile(
        r"\A(?:(?!run_collection\()[\s\S])*"
        r"if \(const auto put_file = run\(env\)\)\s*return \*put_file;\s*return run_collection\(env\);\n\}"
        r"(?:(?!run_collection\()[\s\S])*\nStepResult Engine::run_collection\("
        r"(?:(?!run_collection\()[\s\S])*\Z"),
     "only step() calls run_collection(), after the stack frame of run() is gone"),
    ("firmware/common/upload/src/os_upload_device.cpp", re.compile(
        r"bool body_sent = false;(?:(?!body_sent = true)[\s\S])*"
        r"while \(offset < request\.body_bytes\) \{(?:(?!body_sent = true)[\s\S])*"
        r"\n  \}\n  //[^\n]*\n  body_sent = true;\n\n  if \(const auto fetched"),
     "send() must say the body went out only after its last byte"),
    ("firmware/common/logger/src/os_logger_upload.cpp", re.compile(
        r"if \(j\.kind == Kind::LoadPut\) \{\s*j\.loaded = load_put\(start_config\.thing, \*j\.load\);\s*return;\s*\}\s*"
        r"if \(j\.kind == Kind::SavePut\) \{\s*j\.saved = save_put\(j\.save\);\s*return;\s*\}\s*"
        r"(?://[^\n]*\n\s*)*if \(!storage_ready\)"),
     "osup/put must not wait for the card, whose loss is what it is for"),
    ("firmware/common/logger/src/os_logger_upload.cpp", re.compile(
        r'if \(j\.entry->taken\(\) \|\| j\.entry->refused\(\)\)\s*'
        r'oslog\.printf\("PARQUET ERROR operation=upload reason=%s file=%\.\*s\\n",\s*'
        r'j\.entry->taken\(\) \? "taken" : "refused",'),
     "a taken or refused file must leave its error line"),
    ("firmware/common/logger/src/os_logger_upload.cpp", re.compile(
        r"if \(j\.entry->extent\) \{\s*if \(const auto folded = "
        r"render::add_extent\(\*j\.entry->extent, j\.ledger\);\s*!folded\) \{\s*"
        r"j\.record = std::unexpected\(folded\.error\(\)\);\s*return;\s*\}\s*\}\s*"
        r"(?://[^\n]*\n\s*)*j\.record = j\.entry->refused\(\) && planner_memory &&\s*"
        r"planner_memory->planner\.has_refused_line\(j\.entry->name\)\s*"
        r"\? std::expected<void, up::StorageError>\{\}\s*: append\(\*j\.entry, j\.ledger\);"),
     "every recorded extent, a taken file's too, must reach the summary before its ledger line"),
    ("firmware/common/logger/src/os_logger_upload.cpp", re.compile(
        r"j\.render = render::render\(\s*j\.render_kind, \*j\.context,\s*"
        r"planner_memory \? planner_memory->planner\.latest_mobility\(archive\)\s*: std::nullopt\);"),
     "the Collection must name the mobility of its latest file"),
    ("firmware/common/logger/src/os_logger_upload_render.cpp", re.compile(
        r"const bool moving =\s*mobility \? \*mobility == up::ItemMobility::Moving\s*"
        r": ::config::location_settings\(\)\.mobility ==\s*::config::Mobility::Moving;"
        r"[\s\S]*\.mobility = moving \? stac::Mobility::Moving : stac::Mobility::Fixed,"),
     "the setting is only for a Collection whose latest file is not known"),
    ("firmware/common/logger/src/os_logger_upload.cpp", re.compile(
        r"p->plan\(archive, start_config\.thing, j\.ledger, j\.utc_s,"),
     "the plan must know the clock, or a file of the slot in use goes up"),
    ("firmware/common/logger/src/os_logger_upload.cpp", re.compile(
        r"bool offer_refused, std::uint32_t wait_from,\s*std::string_view first\) override \{\s*(?://[^\n]*\n\s*)*"
        r"Job j\{\.kind = Kind::Plan,\s*\.ledger = ledger,\s*\.utc_s = utc_s,\s*"
        r"\.offer_refused = offer_refused,\s*\.wait_from = wait_from,\s*\.first = first\};"),
     "up.retry and the files that wait for the store must reach the worker"),
    ("firmware/common/logger/src/os_logger_upload.cpp", re.compile(
        r"j\.utc_s,\s*render::census\(j\.ledger\), j\.offer_refused,\s*j\.wait_from,\s*j\.first\);"),
     "up.retry and the files that wait for the store must reach the planner"),
    ("firmware/common/upload/src/os_upload_task.cpp", re.compile(
        r"env\.random = esp_random\(\);"),
     "without a random wait every board comes to the store at the same moment"),
)
# A seek that can grow a FatFs file, in any C or C++ file under
# firmware/common or a board tree firmware/esp-idf-*. vfs_fat_lseek adds the
# offset to the size or position and hands f_lseek an unsigned result, and
# f_lseek on a file opened with FA_WRITE grows the FAT chain to reach it, so
# a negative offset on a 0-byte file grows it to 4 GiB on FAT32 (#297). Two
# shapes count. An fseek, fseeko or lseek from the end or the current
# position (SEEK_END or SEEK_CUR, or the numbers 2 or 1) with an offset that
# is not a zero literal, and a direct f_lseek to anything but 0 or the
# file's own f_size. A call whose file size is checked first carries
# SEEK_ALLOW in a comment that ends at most SEEK_ALLOW_LINES lines before
# it, and a mark covers only the next seek call of any kind.
SEEK_CALL = re.compile(r"\b(?:std::)?(fseeko?|lseek|f_lseek)\s*\(")
SEEK_ZERO = re.compile(r"0[lLuU]*")
SEEK_RELATIVE = ("SEEK_END", "SEEK_CUR", "2", "1")
SEEK_ALLOW = "seek-size-checked"
SEEK_ALLOW_LINES = 2
SEEK_SUFFIXES = (".c", ".cc", ".cpp", ".h", ".hpp")
# Generated or downloaded trees inside a board folder, not our code.
SEEK_SKIP_DIRS = ("build", "managed_components")


def digit_separator(text: str, i: int) -> bool:
    """Whether the ' at i is a C++14 digit separator, as in 1'000 or
    0x1'FF, and not the start of a character literal such as L'a'."""
    if i == 0 or i + 1 >= len(text):
        return False
    if not (text[i - 1].isalnum() and text[i + 1].isalnum()):
        return False
    start = i
    while start > 0 and (text[start - 1].isalnum() or text[start - 1] in "_'"):
        start -= 1
    return text[start].isdigit()


def split_source(text: str) -> tuple[str, list[tuple[int, int]]]:
    """The text with comments and string or character literals turned into
    spaces, newlines kept, so a seek named in a comment is not a call and
    every offset still maps to its line, and the [start, end) spans of the
    comments alone."""
    out = []
    comments = []
    i = 0
    while i < len(text):
        two = text[i:i + 2]
        if two == "//":
            end = text.find("\n", i)
            end = len(text) if end < 0 else end
            comments.append((i, end))
        elif two == "/*":
            end = text.find("*/", i + 2)
            end = len(text) if end < 0 else end + 2
            comments.append((i, end))
        elif text[i] in "\"'" and not (text[i] == "'" and digit_separator(text, i)):
            quote = text[i]
            end = i + 1
            while end < len(text) and text[end] != quote and text[end] != "\n":
                end += 2 if text[end] == "\\" else 1
            end = min(end + 1, len(text))
        else:
            out.append(text[i])
            i += 1
            continue
        out.append("".join(c if c == "\n" else " " for c in text[i:end]))
        i = end
    return "".join(out), comments


def strip_parens(expression: str) -> str:
    """The expression without parentheses that enclose all of it."""
    expression = expression.strip()
    while expression.startswith("(") and expression.endswith(")"):
        depth = 0
        for index, char in enumerate(expression):
            depth += char == "("
            depth -= char == ")"
            if depth == 0 and index < len(expression) - 1:
                return expression
        expression = expression[1:-1].strip()
    return expression


def call_arguments(code: str, start: int) -> list[str] | None:
    """The top level arguments of the call whose ( is at start."""
    depth = 0
    arguments = []
    current = start + 1
    for index in range(start, len(code)):
        char = code[index]
        if char in "([{":
            depth += 1
        elif char in ")]}":
            depth -= 1
            if depth == 0:
                arguments.append(code[current:index].strip())
                return arguments
        elif char == "," and depth == 1:
            arguments.append(code[current:index].strip())
            current = index + 1
    return None


def growing_seek(name: str, arguments: list[str]) -> bool:
    """Whether a seek call can move a file opened for writing past its end."""
    arguments = [strip_parens(argument) for argument in arguments]
    if name == "f_lseek":
        if len(arguments) != 2:
            return False
        offset = arguments[1]
        own_size = r"f_size\(\s*" + re.escape(arguments[0]) + r"\s*\)"
        return not (SEEK_ZERO.fullmatch(offset) or re.fullmatch(own_size, offset))
    if len(arguments) != 3:
        return False
    # A whence that names SEEK_END or SEEK_CUR anywhere, a cast included.
    whence = arguments[2]
    relative = whence in SEEK_RELATIVE or re.search(r"\bSEEK_(?:END|CUR)\b", whence)
    return bool(relative) and not SEEK_ZERO.fullmatch(arguments[1])


def unchecked_relative_seeks(text: str) -> list[int]:
    """Line numbers of growing seek calls that no SEEK_ALLOW mark covers. A
    mark covers the first seek call after it, when that call starts at most
    SEEK_ALLOW_LINES lines below the line the mark is on."""
    code, comments = split_source(text)
    # A mark counts only inside a comment span, so the same words in a
    # string or in code do not.
    marks = [start + m.start() for start, end in comments
             for m in re.finditer(re.escape(SEEK_ALLOW), text[start:end])]
    calls = list(SEEK_CALL.finditer(code))
    covered = set()
    for mark in marks:
        after = next((c for c in calls if c.start() > mark), None)
        if after is not None and \
                code.count("\n", mark, after.start()) <= SEEK_ALLOW_LINES:
            covered.add(after.start())
    found = []
    for match in calls:
        arguments = call_arguments(code, match.end() - 1)
        if arguments is None or not growing_seek(match.group(1), arguments):
            continue
        if match.start() not in covered:
            found.append(code.count("\n", 0, match.start()) + 1)
    return found


def seek_sources(root: Path):
    """Our C and C++ files in firmware/common and each board tree. Skipped
    folders are pruned during the walk, so a build tree is never read."""
    trees = [root / "firmware/common", *sorted((root / "firmware").glob("esp-idf-*"))]
    for tree in trees:
        if not tree.is_dir():
            continue
        for folder, subfolders, files in os.walk(tree):
            subfolders[:] = sorted(d for d in subfolders
                                   if d not in SEEK_SKIP_DIRS and not d.startswith("build"))
            for name in sorted(files):
                if name.endswith(SEEK_SUFFIXES):
                    yield Path(folder) / name


def check_relative_seeks(root: Path) -> None:
    for path in seek_sources(root):
        for line in unchecked_relative_seeks(path.read_text(encoding="utf-8", errors="replace")):
            raise SystemExit(f"FAIL {path.relative_to(root)}:{line}: a seek that can move a "
                             "FatFs file opened for writing past its end grows it, to 4 GiB "
                             "for a negative offset, check the size first and mark it "
                             f"{SEEK_ALLOW} (#297)")


# The scanner flags every shape below and lets the zero, absolute and
# checked ones through.
SEEK_SAMPLES_FLAGGED = (
    "std::fseek(file, -1, SEEK_END);",
    "std::fseek(file, -static_cast<long>(1), SEEK_END);",
    "fseek(file, -back, SEEK_CUR);",
    "fseeko(file, (off_t)-8, SEEK_END);",
    "lseek(fd, -(n + 1), SEEK_END);",
    "std::fseek(file,\n           -8,\n           SEEK_END);",
    "std::fseek(file, back, SEEK_END);",
    # A numeric whence, 2 is SEEK_END and 1 is SEEK_CUR.
    "std::fseek(file, -1, 2);",
    "lseek(fd, -4, 1);",
    # A direct FatFs seek.
    "f_lseek(&fil, 0xFFFFFFFF);",
    "f_lseek(&fil, f_size(&fil) - 1);",
    "f_lseek(&fil, f_size(&other));",
    # A mark covers only the next seek call, here the SEEK_SET one.
    "// seek-size-checked: length >= 12 above\nstd::fseek(file, 0, SEEK_SET);\n"
    "std::fseek(file, -8, SEEK_END);",
    # One mark, two growing seeks, the second is not covered.
    "// seek-size-checked: length >= 12 above\nstd::fseek(file, -8, SEEK_END);\n"
    "std::fseek(file, -4, SEEK_END);",
    # A mark too far above the call.
    "// seek-size-checked: length >= 12 above\n\n\n\nstd::fseek(file, -8, SEEK_END);",
    # A mark after the call covers nothing.
    "std::fseek(file, -8, SEEK_END);  // seek-size-checked",
    # The mark text in a string is not a mark, even after a // in a string.
    "log(\"seek-size-checked\");\nstd::fseek(file, -8, SEEK_END);",
    "const char *label = \"// seek-size-checked\";\nfseek(file, -1, SEEK_END);",
    # A digit separator is not a character literal, both forms are flagged.
    "fseek(file, -1'000, SEEK_END);",
    "fseek(file, -1000, SEEK_END);",
    "std::fseek(file, -0x1'00, SEEK_CUR);",
    # Enclosing parentheses and casts around the whence or the offset.
    "fseek(file, -1, (SEEK_END));",
    "fseek(file, -1, ((SEEK_CUR)));",
    "fseek(file, (-1), SEEK_END);",
    "fseek(file, -1, (2));",
    "fseek(file, -1, static_cast<int>(SEEK_END));",
    "f_lseek((&fil), (0xFFFFFFFF));",
)
SEEK_SAMPLES_ALLOWED = (
    "std::fseek(file, 0, SEEK_END);",
    "std::fseek(file, 0L, SEEK_CUR);",
    "std::fseek(file, 0, 2);",
    "std::fseek(file, size - 1, SEEK_SET);",
    "std::fseek(file, size - 1, 0);",
    "f_lseek(&fil, 0);",
    "f_lseek(&fil, f_size(&fil));",
    "lseek(fd, static_cast<off_t>(offset), SEEK_SET);",
    "fseek(file, (0), (SEEK_END));",
    "f_lseek((&fil), (f_size(&fil)));",
    "fseek(file, 1'000, SEEK_SET);",
    "char c = L'a'; fseek(file, 0, SEEK_END);",
    "// std::fseek(file, -1, SEEK_END);",
    "/* lseek(fd, -1, SEEK_END) */",
    "/* f_lseek(&fil, 0xFFFFFFFF) */",
    "log(\"fseek(file, -1, SEEK_END)\");",
    "// seek-size-checked: length >= 12 above\nstd::fseek(file, -8, SEEK_END);",
    "ok = a &&\n     // seek-size-checked: length >= 12 above\n     std::fseek(file, -8, SEEK_END) == 0;",
)


def seek_tree_proofs(directory: Path) -> None:
    """A growing seek in a board tree fails, the same in a build or managed
    components folder does not."""
    bad = "void f(FILE *file) { std::fseek(file, -1, SEEK_END); }\n"
    for index, (relative, flagged) in enumerate((("firmware/esp-idf-x/main/a.cpp", True),
                              ("firmware/common/x/a.c", True),
                              ("firmware/esp-idf-x/build/x/a.cpp", False),
                              ("firmware/esp-idf-x/build-logger/a.cpp", False),
                              ("firmware/esp-idf-x/managed_components/m/a.hpp", False))):
        tree = directory / f"seek-tree-{index}"
        path = tree / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(bad, encoding="utf-8")
        try:
            check_relative_seeks(tree)
        except SystemExit:
            caught = True
        else:
            caught = False
        if caught != flagged:
            raise SystemExit(f"seek tree scan of {relative} gave {caught}, want {flagged}")


def seek_scanner_proofs() -> None:
    for sample in SEEK_SAMPLES_FLAGGED:
        if not unchecked_relative_seeks(sample):
            raise SystemExit(f"relative seek sample not flagged: {sample!r}")
    for sample in SEEK_SAMPLES_ALLOWED:
        if unchecked_relative_seeks(sample):
            raise SystemExit(f"relative seek sample flagged: {sample!r}")


# The device side of the task lifecycle and the transport scratch (#297), (file,
# text, how often, why).
TASK_GLUE = (
    ("firmware/common/logger/src/os_logger.cpp", "    upload_port::service_task();\n", 1,
     "the storage worker starts and deletes the task on every pass"),
    ("firmware/common/logger/src/os_logger_upload_config.cpp", "  up::task_settings({", 1,
     "every change of the config reaches the lifecycle"),
    ("firmware/common/upload/src/os_upload_task.cpp", "core) != pdPASS) {", 1,
     "a task without a stack is a failed start"),
    ("firmware/common/upload/src/os_upload_task.cpp", "->start_failed(", 1,
     "a failed start backs off"),
    ("firmware/common/upload/src/os_upload_task.cpp", "vTaskDelete(", 1,
     "only the storage worker deletes the task"),
    ("firmware/common/upload/src/os_upload_task.cpp", "  vTaskDelete(handle);\n  handle = nullptr;\n", 1,
     "no handle outlives its task"),
    ("firmware/common/upload/src/os_upload_task.cpp",
     "  delete_task(eSuspended);\n  const long unused = stack_free.exchange(-1);\n"
     "  // Only after the delete, the task used these. No buffer of ours holds a\n"
     "  // secret while no task runs.\n"
     "  context->engine.park();\n  Locked()->reaped();\n", 1,
     "delete the task, then wipe what it used, then allow a new one"),
    ("firmware/common/upload/src/os_upload_task.cpp", "xTaskNotifyGive(handle);", 2,
     "only the floor check and task_wake() notify the task"),
    ("firmware/common/upload/src/os_upload_task.cpp",
     "  constexpr auto kDma = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;\n", 1,
     "the floor counts DMA memory only"),
    ("firmware/common/upload/src/os_upload_task.cpp",
     "    stack_free.store(static_cast<long>(uxTaskGetStackHighWaterMark(nullptr)));\n    if (turn.retry)\n", 1,
     "DIAG shows the task from its first step"),
    ("firmware/common/upload/src/os_upload_task.cpp", "engine.park();", 1,
     "no wipe beside a running task"),
    ("firmware/common/upload/src/os_upload_task.cpp", "    if (!turn.run)\n      break;\n", 1,
     "the task ends when the lifecycle says so"),
    ("firmware/common/upload/src/os_upload_task.cpp",
     "heap_caps_malloc(sizeof(Context), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);", 1,
     "the engine and its buffers live in PSRAM"),
    ("firmware/common/upload/src/os_upload_task.cpp",
     "  dma = dma_now();\n  if (!start_has_free(dma.free))\n"
     "    return std::unexpected(TaskError::LowMemory);\n", 1,
     "no start below the free memory floor"),
    ("firmware/common/upload/src/os_upload_task.cpp",
     "  dma = dma_now();\n  if (!start_leaves_room(dma.largest)) {\n"
     "    delete_task(eBlocked);\n    return std::unexpected(TaskError::NoRoom);\n  }\n"
     "  xTaskNotifyGive(handle);\n", 1,
     "the stack goes back when it leaves no block, before the task may run"),
    ("firmware/common/upload/src/os_upload_task.cpp",
     "  (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);\n  Context &c = *context;\n", 1,
     "the task waits for the floor check before it touches anything"),
    ("firmware/common/upload/src/os_upload_device.h", "  TransportScratch scratch_{};\n", 1,
     "the scratch lives in the PSRAM block of the task"),
    ("firmware/common/upload/src/os_upload_device.cpp",
     "  TransportScratch &scratch = scratch_;\n  const ScratchLease lease(scratch);\n", 1,
     "a lease wipes the scratch on every exit"),
    ("firmware/common/upload/src/os_upload_device.cpp", "TransportScratch", 1,
     "no static scratch in internal RAM"),
)


def check_task_glue(root: Path) -> None:
    for relative, text, count, why in TASK_GLUE:
        found = (root / relative).read_text(encoding="utf-8").count(text)
        if found != count:
            raise SystemExit(f"FAIL {relative}: {text.strip()!r} {found} times, {why} (#297)")


def check_glue(root: Path) -> None:
    relative = "firmware/common/logger/src/os_logger_upload_config.cpp"
    source = (root / relative).read_text(encoding="utf-8")
    if len(GLUE_LINK.findall(source)) != 1:
        raise SystemExit(f"FAIL {relative}: a BLE request must be judged by "
                         "conf::ble_link_authenticated on its own link_generation")
    if "ble::link().authenticated &&" in source:
        raise SystemExit(f"FAIL {relative}: the open link's state judges a request")
    if len(GLUE_CA_REMOVE.findall(source)) != 1:
        raise SystemExit(f"FAIL {relative}: ca_remove must fail while the flash "
                         "volume of an image that has one is not mounted")
    render = "firmware/common/logger/src/os_logger_upload_render.cpp"
    text = (root / render).read_text(encoding="utf-8")
    if len(GLUE_RENDER_FOLD.findall(text)) != 1:
        raise SystemExit(f"FAIL {render}: render() must fold a held census union")
    upload = "firmware/common/logger/src/os_logger_upload.cpp"
    upload_text = (root / upload).read_text(encoding="utf-8")
    if len(GLUE_APPEND_SIZE.findall(upload_text)) != 1:
        raise SystemExit(f"FAIL {upload}: append() must check ftell() > 0 before seeking with SEEK_SET (#297)")
    if len(GLUE_APPEND_READ_ERROR.findall(upload_text)) != 1:
        raise SystemExit(f"FAIL {upload}: append() must fail on a read error of the last byte (#297)")
    for name, pattern, why in GLUE_NAMES:
        if len(pattern.findall((root / name).read_text(encoding="utf-8"))) != 1:
            raise SystemExit(f"FAIL {name}: {why} (record 0007)")
    check_task_glue(root)
    check_relative_seeks(root)


GLUE_SOURCES = ("firmware/common/logger/src/os_logger_upload_config.cpp",
                "firmware/common/logger/src/os_logger_upload_render.cpp",
                "firmware/common/logger/src/os_logger_upload.cpp",
                "firmware/common/logger/src/os_logger.cpp",
                "firmware/common/upload/src/os_upload_task.cpp",
                "firmware/common/upload/src/os_upload_engine.cpp",
                "firmware/common/upload/src/os_upload_device.cpp",
                "firmware/common/upload/src/os_upload_device.h")
# Each glue guard is load bearing, check_glue fails without it (#285, #297).
GLUE_MUTATIONS = (
    ("the worker never starts the upload task",
     "os_logger.cpp", "    upload_port::service_task();\n", ""),
    ("a config change never reaches the lifecycle",
     "os_logger_upload_config.cpp", "  up::task_settings({", "  static_cast<void>(up::Settings{"),
    ("run() calls run_collection() on its own frame",
     "os_upload_engine.cpp", "      return StepResult{.state = State::Uploading};\n    }\n    return std::nullopt;\n",
     "      return StepResult{.state = State::Uploading};\n    }\n    return run_collection(env);\n"),
    ("a failed xTaskCreate counts as started",
     "os_upload_task.cpp", "core) != pdPASS) {", "core) == pdFAIL + 7) {"),
    ("the handle outlives the task",
     "os_upload_task.cpp", "  vTaskDelete(handle);\n  handle = nullptr;\n", "  vTaskDelete(handle);\n"),
    ("the task deletes itself",
     "os_upload_task.cpp", "    vTaskSuspend(nullptr);\n", "    vTaskDelete(nullptr);\n"),
    ("a stopped engine keeps its secrets",
     "os_upload_task.cpp", "  context->engine.park();\n", ""),
    ("park() runs beside the task",
     "os_upload_task.cpp", "  delete_task(eSuspended);\n", "  context->engine.park();\n  delete_task(eSuspended);\n"),
    ("the worker never allows a new task",
     "os_upload_task.cpp", "  Locked()->reaped();\n", ""),
    ("the task never ends",
     "os_upload_task.cpp", "    if (!turn.run)\n      break;\n", ""),
    ("the engine moves to internal RAM",
     "os_upload_task.cpp", "MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT", "MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT"),
    ("a start below the free memory floor",
     "os_upload_task.cpp", "  if (!start_has_free(dma.free))\n", "  if (false)\n"),
    ("a start that leaves no block",
     "os_upload_task.cpp", "  if (!start_leaves_room(dma.largest)) {\n", "  if (false) {\n"),
    ("the task is notified before the floor check",
     "os_upload_task.cpp", "  // The heap cannot say beforehand", "  xTaskNotifyGive(handle);\n  // The heap cannot say beforehand"),
    ("the floor counts all internal memory",
     "os_upload_task.cpp", "kDma = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;", "kDma = MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL;"),
    ("DIAG shows no task inside its first step",
     "os_upload_task.cpp",
     "    stack_free.store(static_cast<long>(uxTaskGetStackHighWaterMark(nullptr)));\n    if (turn.retry)\n",
     "    if (turn.retry)\n"),
    ("the task runs before the floor check",
     "os_upload_task.cpp", "  (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);\n", ""),
    ("the scratch is static again",
     "os_upload_device.cpp", "  TransportScratch &scratch = scratch_;\n",
     "  static TransportScratch scratch;\n"),
    ("render() checks a held census and never folds it",
     "os_logger_upload_render.cpp", "    adopt(acc, context.ledger);\n  }\n", "  }\n"),
    ("ca_remove succeeds while the flash volume is not mounted",
     "os_logger_upload_config.cpp", "return !kFlashVolume;", "return true;"),
    ("a BLE request is judged by the open link",
     "os_logger_upload_config.cpp", "conf::ble_link_authenticated(", "conf::ble_link_trusted("),
    ("append() uses negative SEEK_END on a new FatFs ledger file",
     "os_logger_upload.cpp", "ok = std::fseek(file, size - 1, SEEK_SET) == 0;",
     "ok = std::fseek(file, -1, SEEK_END) == 0;"),
    ("append() skips size > 0 guard before seeking to size - 1",
     "os_logger_upload.cpp", "if (ok && size > 0) {", "if (ok) {"),
    ("append() treats EOF on the last byte as a clean end",
     "os_logger_upload.cpp", "if (last == EOF)\n      ok = false;\n", ""),
    ("the transport never says the body went out",
     "os_upload_device.cpp", "  body_sent = true;\n", ""),
    ("the transport says so before the body",
     "os_upload_device.cpp", "  std::uint64_t offset = 0;\n", "  body_sent = true;\n  std::uint64_t offset = 0;\n"),
    ("osup/put waits for the card",
     "os_logger_upload.cpp", "  if (j.kind == Kind::SavePut) {", "  if (storage_ready && j.kind == Kind::SavePut) {"),
    ("a taken file leaves no log line",
     "os_logger_upload.cpp", "PARQUET ERROR operation=upload reason=%s", "UPLOAD %s"),
    ("a refused file leaves no log line",
     "os_logger_upload.cpp", "if (j.entry->taken() || j.entry->refused())", "if (j.entry->taken())"),
    ("the extent of a taken file stays out of the summary",
     "os_logger_upload.cpp", "    if (j.entry->extent) {", "    if (j.entry->extent && !j.entry->unsent()) {"),
    ("the Collection names the setting",
     "os_logger_upload.cpp", "planner_memory ? planner_memory->planner.latest_mobility(archive)", "planner_memory ? std::nullopt"),
    ("the mobility of the latest file is dropped",
     "os_logger_upload_render.cpp", "mobility ? *mobility == up::ItemMobility::Moving", "false ? *mobility == up::ItemMobility::Moving"),
    ("up.retry is lost on the way to the worker",
     "os_logger_upload.cpp", "          .offer_refused = offer_refused,\n", ""),
    ("the files that wait are lost on the way to the worker",
     "os_logger_upload.cpp", "          .wait_from = wait_from,\n", ""),
    ("the worker never hears of the remembered PUT",
     "os_logger_upload.cpp", ".wait_from = wait_from,\n          .first = first};", ".wait_from = wait_from};"),
    ("up.retry is lost on the way to the planner",
     "os_logger_upload.cpp", "j.offer_refused, j.wait_from,", "false, j.wait_from,"),
    ("the files that wait are lost on the way to the planner",
     "os_logger_upload.cpp", "j.offer_refused, j.wait_from,", "j.offer_refused, up::kNoWait,"),
    ("the planner never hears of the remembered PUT",
     "os_logger_upload.cpp", "j.wait_from,\n                       j.first);", "j.wait_from);"),
    ("every board goes on at the same moment",
     "os_upload_task.cpp", "  env.random = esp_random();\n", ""),
    ("the worker plans without the clock",
     "os_logger_upload.cpp", "j.ledger, j.utc_s,", "j.ledger, 0,"),
    # Leaves the append() size pattern intact, so only the seek scan sees it.
    ("append() seeks back with a cast negative SEEK_END",
     "os_logger_upload.cpp", "ok = ok && std::fseek(file, 0, SEEK_END) == 0;",
     "ok = ok && std::fseek(file, -static_cast<long>(1), SEEK_END) == 0;"),
    ("check_file() seeks back from the end with no size check mark",
     "os_logger.cpp", "// seek-size-checked: length >= 12, file is rb", "//"),
    ("check_sidecar() seeks back from the end with no size check mark",
     "os_logger.cpp", "// seek-size-checked: length >= kMinSidecarBytes", "//"),
    # The mark above the statement covers its first seek, the SEEK_SET one.
    ("check_file() marks the statement instead of the seek from the end",
     "os_logger.cpp",
     "        const bool read = std::fseek(file, 0, SEEK_SET) == 0 &&\n"
     "                          std::fread(magic, 1, 4, file) == 4 &&\n"
     "                          // seek-size-checked: length >= 12, file is rb\n",
     "        // seek-size-checked: length >= 12, file is rb\n"
     "        const bool read = std::fseek(file, 0, SEEK_SET) == 0 &&\n"
     "                          std::fread(magic, 1, 4, file) == 4 &&\n"),
)


def glue_mutation_proofs(root: Path, directory: Path) -> None:
    for index, (name, file, old, new) in enumerate(GLUE_MUTATIONS):
        mutant = directory / f"glue-{index}"
        for relative in GLUE_SOURCES:
            (mutant / relative).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(root / relative, mutant / relative)
        target = mutant / next(s for s in GLUE_SOURCES if s.endswith(f"/{file}"))
        text = target.read_text(encoding="utf-8")
        if text.count(old) != 1:
            raise SystemExit(f"glue mutation '{name}' text is not in {file} once")
        target.write_text(text.replace(old, new), encoding="utf-8")
        try:
            check_glue(mutant)
        except SystemExit:
            print(f"upload glue mutation caught: {name}")
            continue
        raise SystemExit(f"glue mutation '{name}' was not caught")


def compile_flags(root: Path) -> list[str]:
    return ["clang++", CXX_STD, "-Wall", "-Wextra", "-Werror", "-I", str(root / "firmware/common/src")]


def build(root: Path, tests: Path, upload: Path, executable: Path, sanitize: bool) -> None:
    command = [*compile_flags(root), str(tests),
               *(str(upload / source) for source in SOURCES), "-o", str(executable)]
    if sanitize:
        command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
    subprocess.run(command, check=True)


def mutation_proofs(root: Path, directory: Path, arguments: list[str], mutations: tuple) -> None:
    """Each guard in `mutations` is load bearing, the tests fail without it."""
    upload = root / "firmware/common/upload/src"
    # Objects once, with -O1 because every mutant runs them. A .cpp mutant
    # rebuilds only its own file, a header mutant every file that includes it.
    objects = directory / "objects"
    objects.mkdir()
    units = {"test_upload.cpp": root / "tools/test_upload.cpp",
             **{source: upload / source for source in SOURCES}}

    # Most of a mutant's build is the standard library, so it is parsed once.
    # The build above goes without this header and proves the includes.
    standard = directory / "standard.h"
    names = sorted({name for path in [*upload.iterdir(), units["test_upload.cpp"]]
                    if path.suffix in {".h", ".cpp"}
                    for name in re.findall(r"^#include <([a-z_]+)>$", path.read_text(encoding="utf-8"), re.M)})
    standard.write_text("".join(f"#include <{name}>\n" for name in names), encoding="utf-8")
    precompiled = directory / "standard.pch"

    def precompile() -> None:
        subprocess.run([*compile_flags(root), "-fpch-instantiate-templates",
                        "-c", "-x", "c++-header", str(standard), "-o", str(precompiled)], check=True)

    includes: dict[str, set[str]] = {}

    def compile_unit(name: str, source: Path) -> None:
        depends = objects / f"{name}.d"
        subprocess.run([*compile_flags(root), "-O1", "-MMD", "-MF", str(depends),
                        "-c", str(source), "-o", str(objects / f"{name}.o")], check=True)
        includes[name] = {Path(item).name for item in depends.read_text(encoding="utf-8").split()}

    def prove(index: int, name: str, relative: str, old: str, new: str) -> str:
        # Each mutant has its own folder, so mutants run side by side.
        # test_upload.cpp includes "../firmware/common/upload/src/...", so the
        # mutant keeps the same layout.
        mutant = directory / f"mutant-{index}"
        shutil.copytree(upload, mutant / "firmware/common/upload/src")
        (mutant / "tools").mkdir()
        shutil.copy(root / "tools/test_upload.cpp", mutant / "tools/test_upload.cpp")
        target = mutant / "firmware/common/upload/src" / relative
        text = target.read_text()
        if text.count(old) != 1:
            raise SystemExit(f"mutation '{name}' text is not in {relative} once")
        target.write_text(text.replace(old, new))
        executable = mutant / "upload-test"
        changed = [relative] if relative in units else [unit for unit in units if relative in includes[unit]]
        if not changed:
            raise SystemExit(f"mutation '{name}', nothing includes {relative}")
        linked = {unit: objects / f"{unit}.o" for unit in units}
        for unit in changed:
            source = mutant / ("tools" if unit == "test_upload.cpp" else "firmware/common/upload/src") / unit
            linked[unit] = mutant / f"{unit}.o"
            subprocess.run([*compile_flags(root), "-include-pch", str(precompiled),
                            "-c", str(source), "-o", str(linked[unit])], check=True)
        subprocess.run(["clang++", *map(str, linked.values()), "-o", str(executable)], check=True)
        result = subprocess.run([str(executable), *arguments], capture_output=True, text=True)
        if result.returncode == 0:
            raise SystemExit(f"mutation '{name}' was not caught")
        failed = result.stderr.strip().splitlines()
        return failed[-1][-90:] if failed else "abort"

    with ThreadPoolExecutor(max_workers=os.cpu_count() or 1) as pool:
        for done in [pool.submit(precompile), *(pool.submit(compile_unit, *unit) for unit in units.items())]:
            done.result()
        futures = [pool.submit(prove, index, *mutation) for index, mutation in enumerate(mutations)]
        for (name, *_), future in zip(mutations, futures):
            print(f"upload mutation caught: {name} ({future.result()})")


# The gate tasks upload-test, upload-mutations-test and upload-mutations-b-test.
PARTS = 3


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--skip-mutations", action="store_true")
    parser.add_argument("--part", type=int, choices=range(1, PARTS + 1),
                        help=f"only this one of {PARTS} parts of the mutations, the gate runs each as a task. "
                             "The checks without a mutant are in part 1")
    args = parser.parse_args()
    if args.part and args.skip_mutations:
        parser.error("--part selects mutations, --skip-mutations runs none")
    # One in PARTS, so each part gets its share of the slow headers.
    mutations = tuple(MUTATIONS[args.part - 1::PARTS] if args.part else MUTATIONS)
    root = Path(__file__).resolve().parent.parent
    upload = root / "firmware/common/upload/src"
    slugs = footer_slugs(root)
    if args.part and args.part > 1:
        with tempfile.TemporaryDirectory(prefix="os-upload-") as directory:
            targets = Path(directory) / "targets.txt"
            targets.write_text(golden_lines(root), encoding="utf-8")
            mutation_proofs(root, Path(directory), [str(targets), *slugs], mutations)
        print(f"upload mutations, part {args.part} of {PARTS}, {len(mutations)} of {len(MUTATIONS)} caught")
        return
    check_header_guard(root)
    check_no_url(root)
    check_glob_fits_stac(root)
    seek_scanner_proofs()
    check_glue(root)
    with tempfile.TemporaryDirectory(prefix="os-upload-") as directory:
        seek_tree_proofs(Path(directory))
        executable = Path(directory) / "upload-test"
        build(root, root / "tools/test_upload.cpp", upload, executable, args.sanitize)
        targets = Path(directory) / "targets.txt"
        targets.write_text(golden_lines(root), encoding="utf-8")
        arguments = [str(targets), *slugs]
        subprocess.run([str(executable), *arguments], check=True)
        if not args.skip_mutations:
            glue_mutation_proofs(root, Path(directory))
            mutation_proofs(root, Path(directory), arguments, mutations)
    print("upload SigV4 vectors, STS body and parser, policy, admission, order, "
          "targets, requests, ledger, status, extent, planner and engine passed, dev keys for "
          f"{len(slugs)} footer slugs"
          + ("" if args.skip_mutations else f", {len(mutations)} of {len(MUTATIONS)} mutations and "
                                           f"{len(GLUE_MUTATIONS)} glue mutations caught"))


if __name__ == "__main__":
    main()
