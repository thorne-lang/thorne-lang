#include "lsp/lsp_server.hpp"

#include <cstdio>
#include <limits>
#include "protocol.hpp"
#include <filesystem>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include <llvm/Support/JSON.h>
#include <llvm/Support/raw_ostream.h>

#include "diagnostics.hpp"
#include "driver.hpp"

namespace fs = std::filesystem;
namespace json = llvm::json;

using std::string;
using std::vector;
using std::unordered_map;

namespace lang::lsp {
namespace {

void send_message(const string& body) {
    std::cout << "Content-Length: " << body.size() << "\r\n\r\n" << body;
    std::cout.flush();
}

void send_error(const json::Value* id, int code, const char* message) {
    string response;
    llvm::raw_string_ostream os(response);
    json::OStream j(os);
    j.object([&] {
        j.attribute("jsonrpc", "2.0");
        if (id) j.attribute("id", *id); else j.attribute("id", nullptr);
        j.attributeObject("error", [&] {
            j.attribute("code", code);
            j.attribute("message", message);
        });
    });
    os.flush();
    send_message(response);
}

void publish_diagnostics(const string& uri, const string& text, const fs::path* file_path) {
    DiagnosticEngine diag;
    diag.set_max_errors(25);
    if (file_path) {
        Driver driver(diag);
        driver.check_buffer(*file_path, text);
    }
    string out_str;
    llvm::raw_string_ostream os(out_str);
    json::OStream j(os);

    j.object([&] {
        j.attribute("jsonrpc", "2.0");
        j.attribute("method", "textDocument/publishDiagnostics");
        j.attributeObject("params", [&] {
            j.attribute("uri", uri);
            j.attributeArray("diagnostics", [&] {
                for(const auto& d : diag.get_diagnostics()) {
                    int line = d.location.line > 0 ? static_cast<int>(d.location.line) - 1 : 0;
                    auto source_line = protocol::line_at(text, line);
                    const auto byte = d.location.column > 0 ? d.location.column - 1 : 0;
                    const auto start = protocol::column_at(source_line, byte, false);
                    std::size_t end = start.utf16;
                    if (start.byte < source_line.size()) {
                        end += static_cast<unsigned char>(source_line[start.byte]) >= 0xf0 ? 2 : 1;
                    }
                    int sev  = (d.severity == Severity::Warning) ? 2 : 1;

                    j.object([&] {
                        j.attributeObject("range", [&] {
                            j.attributeObject("start", [&] {
                                j.attribute("line", line);
                                j.attribute("character", static_cast<int>(start.utf16));
                            });
                            j.attributeObject("end", [&] {
                                j.attribute("line", line);
                                j.attribute("character", static_cast<int>(end));
                            });
                        });
                        j.attribute("severity", sev);
                        j.attribute("source", "thorne");
                        j.attribute("message", d.message);
                    });
                }
            });
        });
    });

    os.flush();
    send_message(out_str);
}

} // namespace

int run_server() {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif

    unordered_map<string, string> open_docs;

    bool initialized = false, shutdown = false;
    while(true) {
        string payload;
        auto frame = protocol::read_frame(std::cin, payload);
        if (frame == protocol::Frame::eof) return shutdown ? 0 : 1;
        if (frame == protocol::Frame::invalid) return 1;

        auto parsed = json::parse(payload);
        if (!parsed) {
            llvm::consumeError(parsed.takeError());
            send_error(nullptr, -32700, "Parse error");
            continue;
        }
        auto* obj = parsed->getAsObject();
        if (!obj) { send_error(nullptr, -32600, "Invalid Request"); continue; }
        auto method = obj->getString("method");
        auto* id_val = obj->get("id");
        if (!method) continue; // Responses have no method.
        if (*method == "exit") return shutdown ? 0 : 1;
        if (shutdown || (*method == "initialize" && initialized)) {
            if (id_val) send_error(id_val, -32600, "Invalid Request");
            continue;
        }
        if (*method != "initialize" && !initialized) {
            if (id_val) send_error(id_val, -32002, "Server not initialized");
            continue;
        }

        if (*method == "initialize" && id_val) {
            initialized = true;
            string resp;
            llvm::raw_string_ostream os(resp);
            json::OStream j(os);
            j.object([&] {
                j.attribute("jsonrpc", "2.0");
                j.attribute("id", *id_val);
                j.attributeObject("result", [&] {
                    j.attributeObject("capabilities", [&] {
                        j.attribute("positionEncoding", "utf-16");
                        j.attributeObject("textDocumentSync", [&] {
                            j.attribute("openClose", true);
                            j.attribute("change", 1); // Full document sync
                        });
                        j.attributeObject("completionProvider", [&] {
                            j.attributeArray("triggerCharacters", [&] {
                                j.value(".");
                                j.value(":");
                            });
                        });
                    });
                });
            });
            os.flush();
            send_message(resp);
        } else if(*method == "shutdown" && id_val) {
            shutdown = true;
            string resp;
            llvm::raw_string_ostream os(resp);
            json::OStream j(os);
            j.object([&] {
                j.attribute("jsonrpc", "2.0");
                j.attribute("id", *id_val);
                j.attribute("result", nullptr);
            });
            os.flush();
            send_message(resp);
        } else if(*method == "textDocument/didOpen") {
            if(auto* params = obj->getObject("params")) {
                if(auto* td = params->getObject("textDocument")) {
                    auto uri = td->getString("uri");
                    auto text = td->getString("text");
                    if(uri && text) {
                        if (auto path = protocol::file_path(uri->str())) {
                            auto& contents = open_docs[uri->str()];
                            contents = text->str();
                            publish_diagnostics(uri->str(), contents, &*path);
                        }
                    }
                }
            }
        } else if(*method == "textDocument/didChange") {
            if(auto* params = obj->getObject("params")) {
                if(auto* td = params->getObject("textDocument")) {
                    auto uri = td->getString("uri");
                    auto* changes = params->getArray("contentChanges");
                    if(uri && open_docs.contains(uri->str()) && changes && !changes->empty()) {
                        if (auto* change = changes->back().getAsObject()) {
                            if (auto text = change->getString("text")) {
                                if (auto path = protocol::file_path(uri->str())) {
                                    auto& contents = open_docs.at(uri->str());
                                    contents = text->str();
                                    publish_diagnostics(uri->str(), contents, &*path);
                                }
                            }
                        }
                    }
                }
            }
        } else if (*method == "textDocument/didClose") {
            if (auto* params = obj->getObject("params")) {
                if (auto* td = params->getObject("textDocument")) {
                    if (auto uri = td->getString("uri"); uri && open_docs.erase(uri->str())) {
                        publish_diagnostics(uri->str(), "", nullptr);
                    }
                }
            }
        } else if(*method == "textDocument/completion" && id_val) {
            string uri;
            int line = 0;
            int character = 0;
            if(auto* params = obj->getObject("params")) {
                if(auto* td = params->getObject("textDocument")) {
                    if(auto u = td->getString("uri")) uri = u->str();
                }
                if(auto* pos = params->getObject("position")) {
                    if(auto l = pos->getInteger("line")) line = static_cast<int>(std::clamp<int64_t>(*l, 0, std::numeric_limits<int>::max()));
                    if(auto c = pos->getInteger("character")) character = static_cast<int>(std::clamp<int64_t>(*c, 0, std::numeric_limits<int>::max()));
                }
            }

            vector<Driver::CompletionSymbol> syms;
            if(!uri.empty() && open_docs.contains(uri)) {
                DiagnosticEngine quiet;
                Driver driver(quiet);
                const auto& text = open_docs.at(uri);
                auto offset = protocol::column_at(protocol::line_at(text, line), character, true);
                if (auto path = protocol::file_path(uri)) {
                    syms = driver.get_completions(*path, text, line, static_cast<int>(offset.byte));
                }
            }

            string resp;
            llvm::raw_string_ostream os(resp);
            json::OStream j(os);
            j.object([&] {
                j.attribute("jsonrpc", "2.0");
                j.attribute("id", *id_val);
                j.attributeArray("result", [&] {
                    for(const auto& s : syms) {
                        j.object([&] {
                            j.attribute("label", s.label);
                            j.attribute("kind", s.kind);
                            j.attribute("detail", s.detail);
                            j.attribute("insertText", s.insert_text);
                        });
                    }
                    const char* kws[] = {
                        "load", "use", "namespace", "struct", "enum", "extend",
                        "func", "let", "const", "return", "if", "else", "while",
                        "for", "in", "loop", "break", "continue", "switch", "case", "default",
                        "int", "float", "bool", "char", "str", "void"
                    };
                    for(const char* kw : kws) {
                        j.object([&] {
                            j.attribute("label", kw);
                            j.attribute("kind", 14); // Keyword
                        });
                    }
                });
            });
            os.flush();
            send_message(resp);
        } else if (id_val) {
            send_error(id_val, -32601, "Method not found");
        }
    }
}

}
