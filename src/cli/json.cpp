// SPDX-License-Identifier: Apache-2.0
// Small JSON value for rith's reports: ordered objects, a writer and a parser.
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "rith/cli.hpp"

namespace rith::cli {

Json& Json::operator[](const std::string& key) {
  if (kind_ == Kind::Null) kind_ = Kind::Object;
  if (kind_ != Kind::Object) throw std::logic_error("json: not an object");
  for (auto& [k, v] : items_)
    if (k == key) return v;
  items_.emplace_back(key, Json());
  return items_.back().second;
}

const Json* Json::find(const std::string& key) const {
  if (kind_ != Kind::Object) return nullptr;
  for (const auto& [k, v] : items_)
    if (k == key) return &v;
  return nullptr;
}

void Json::push_back(Json v) {
  if (kind_ == Kind::Null) kind_ = Kind::Array;
  if (kind_ != Kind::Array) throw std::logic_error("json: not an array");
  items_.emplace_back(std::string(), std::move(v));
}

std::size_t Json::size() const { return items_.size(); }

namespace {

void escape(std::string& out, const std::string& s) {
  out += '"';
  for (const unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  out += '"';
}

void newline(std::string& out, int indent, int depth) {
  if (indent <= 0) return;
  out += '\n';
  out.append(static_cast<std::size_t>(indent * depth), ' ');
}

}  // namespace

void Json::dump_to(std::string& out, int indent, int depth) const {
  switch (kind_) {
    case Kind::Null: out += "null"; break;
    case Kind::Bool: out += bool_ ? "true" : "false"; break;
    case Kind::Integer: out += std::to_string(int_); break;
    case Kind::Number: {
      if (!std::isfinite(num_)) {
        out += "null";
        break;
      }
      char buf[32];
      std::snprintf(buf, sizeof buf, "%.10g", num_);
      out += buf;
      break;
    }
    case Kind::String: escape(out, str_); break;
    case Kind::Array:
    case Kind::Object: {
      const bool obj = kind_ == Kind::Object;
      out += obj ? '{' : '[';
      if (items_.empty()) {
        out += obj ? '}' : ']';
        break;
      }
      // Short arrays of plain values stay on one line.
      bool flat = !obj && items_.size() <= 16;
      for (const auto& [k, v] : items_)
        if (v.kind_ == Kind::Array || v.kind_ == Kind::Object) flat = false;
      for (std::size_t i = 0; i < items_.size(); ++i) {
        if (i) out += flat && indent > 0 ? ", " : ",";
        if (!flat) newline(out, indent, depth + 1);
        if (obj) {
          escape(out, items_[i].first);
          out += indent > 0 ? ": " : ":";
        }
        items_[i].second.dump_to(out, indent, depth + 1);
      }
      if (!flat) newline(out, indent, depth);
      out += obj ? '}' : ']';
      break;
    }
  }
}

std::string Json::dump(int indent) const {
  std::string s;
  dump_to(s, indent, 0);
  return s;
}

namespace {

struct Parser {
  const std::string& s;
  std::size_t i = 0;
  [[noreturn]] void fail(const std::string& what) const {
    throw std::runtime_error("json: " + what + " at offset " + std::to_string(i));
  }
  void ws() {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\r' || s[i] == '\t')) ++i;
  }
  bool lit(const char* w) {
    std::size_t n = 0;
    while (w[n]) ++n;
    if (s.compare(i, n, w) != 0) return false;
    i += n;
    return true;
  }
  std::string string() {
    if (s[i] != '"') fail("expected a string");
    ++i;
    std::string r;
    while (i < s.size() && s[i] != '"') {
      char c = s[i++];
      if (c != '\\') {
        r += c;
        continue;
      }
      if (i >= s.size()) fail("bad escape");
      c = s[i++];
      switch (c) {
        case 'n': r += '\n'; break;
        case 't': r += '\t'; break;
        case 'r': r += '\r'; break;
        case 'b': r += '\b'; break;
        case 'f': r += '\f'; break;
        case 'u': {
          if (i + 4 > s.size()) fail("bad \\u escape");
          const unsigned cp = static_cast<unsigned>(std::strtoul(s.substr(i, 4).c_str(), nullptr, 16));
          i += 4;
          if (cp < 0x80) {
            r += static_cast<char>(cp);
          } else if (cp < 0x800) {
            r += static_cast<char>(0xC0 | (cp >> 6));
            r += static_cast<char>(0x80 | (cp & 0x3F));
          } else {
            r += static_cast<char>(0xE0 | (cp >> 12));
            r += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            r += static_cast<char>(0x80 | (cp & 0x3F));
          }
          break;
        }
        default: r += c;
      }
    }
    if (i >= s.size()) fail("unterminated string");
    ++i;
    return r;
  }
  Json value() {
    ws();
    if (i >= s.size()) fail("unexpected end");
    const char c = s[i];
    if (c == '{') {
      ++i;
      Json o = Json::object();
      ws();
      if (i < s.size() && s[i] == '}') return ++i, o;
      for (;;) {
        ws();
        std::string k = string();
        ws();
        if (i >= s.size() || s[i] != ':') fail("expected ':'");
        ++i;
        o[k] = value();
        ws();
        if (i < s.size() && s[i] == ',') { ++i; continue; }
        if (i < s.size() && s[i] == '}') return ++i, o;
        fail("expected ',' or '}'");
      }
    }
    if (c == '[') {
      ++i;
      Json a = Json::array();
      ws();
      if (i < s.size() && s[i] == ']') return ++i, a;
      for (;;) {
        a.push_back(value());
        ws();
        if (i < s.size() && s[i] == ',') { ++i; continue; }
        if (i < s.size() && s[i] == ']') return ++i, a;
        fail("expected ',' or ']'");
      }
    }
    if (c == '"') return Json(string());
    if (lit("true")) return Json(true);
    if (lit("false")) return Json(false);
    if (lit("null")) return Json();
    const std::size_t start = i;
    bool real = false;
    while (i < s.size() && (std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == '-' || s[i] == '+' ||
                            s[i] == '.' || s[i] == 'e' || s[i] == 'E')) {
      if (s[i] == '.' || s[i] == 'e' || s[i] == 'E') real = true;
      ++i;
    }
    if (start == i) fail("unexpected character");
    const std::string num = s.substr(start, i - start);
    if (real) return Json(std::strtod(num.c_str(), nullptr));
    return Json(std::strtoll(num.c_str(), nullptr, 10));
  }
};

}  // namespace

Json Json::parse(const std::string& text) {
  Parser p{text};
  Json v = p.value();
  p.ws();
  if (p.i != text.size()) p.fail("trailing characters");
  return v;
}

}  // namespace rith::cli
