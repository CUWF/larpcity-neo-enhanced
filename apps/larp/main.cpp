// `larp`: the command-line front end (port of apps/larp main.rs; the
// commands the C++ build has so far are `run` and `config`).
//
// Every command reads the user's own files and writes only to stdout or to
// the user's cache and data directories (outside the repository).
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include <windows.h>

#ifdef LARP_RUST_GPU
#include "agility.h"
#endif
#include "cli.h"
#include "edition.h"
#include "larp/core/config.h"
#include "larp/core/log.h"
#include "run.h"
#include "start.h"

namespace {

using namespace larp;

std::string utf8(const wchar_t* wide) {
  const int n = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
  std::string out(n > 0 ? static_cast<usize>(n) - 1 : 0, '\0');
  if (n > 1) WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), n, nullptr, nullptr);
  return out;
}

std::string utf8(const Path& p) {
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}

// One log setup for every command, on stderr. `LARP_LOG` picks the most
// verbose level shown (`error`, `warn`, `info`, `debug`, `trace`; the first
// bare level of a `target=level,level` list as the Rust takes); info without
// it, as the Rust's release build.
void init_logging() {
  LogOptions options;
  options.cap = Level::Info;
  char value[256] = {};
  const DWORD n = GetEnvironmentVariableA("LARP_LOG", value, sizeof value);
  if (n > 0 && n < sizeof value) {
    std::string_view rest(value, n);
    while (!rest.empty()) {
      const usize comma = rest.find(',');
      const std::string_view part = rest.substr(0, comma);
      rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
      if (part.find('=') != std::string_view::npos) continue;
      if (part == "error") options.cap = Level::Error;
      else if (part == "warn") options.cap = Level::Warn;
      else if (part == "info") options.cap = Level::Info;
      else if (part == "debug") options.cap = Level::Debug;
      else if (part == "trace") options.cap = Level::Trace;
      else continue;
      break;
    }
  }
  log_init(options);
}

int show_config() {
  const Result<Config> cfg = Config::load();
  if (!cfg) {
    std::fprintf(stderr, "Error: reading the configuration: %s\n", std::string(errc_text(cfg.error().code)).c_str());
    return 1;
  }
  const std::string game = app::start::describe_game_dir(cfg->game_dir);
  // The Rust's larp_core::i18n is not ported: this build's texts are English
  // whatever `--lang` or the system asks for.
  std::printf("build       : %s, %s\n", app::edition::build().c_str(), std::string(app::edition::kWhat).c_str());
  std::printf("language    : en (English)\n");
  std::printf("game_dir    : %s\n", game.c_str());
  std::printf("cache_dir   : %s\n", utf8(cfg->cache_dir).c_str());
  std::printf("data_dir    : %s\n", utf8(cfg->data_dir).c_str());
  std::vector<Path> all;
  if (cfg->game_dir) all.push_back(*cfg->game_dir);
  all.push_back(cfg->cache_dir);
  all.push_back(cfg->data_dir);
  for (const Path& p : all) {
    if (const Result<void> ok = ensure_outside_repo(p); !ok)
      std::printf("POLICY VIOLATION: %s is inside a repository (%s)\n", utf8(p).c_str(),
                  std::string(errc_text(ok.error().code)).c_str());
  }
  return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
#ifdef LARP_RUST_GPU
  // Before anything loads Direct3D 12 (agility.h).
  app::choose_agility();
#endif
  init_logging();
  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) args.push_back(utf8(argv[i]));
  const std::expected<app::Cli, std::string> cli = app::parse(args);
  if (!cli) {
    std::fprintf(stderr, "%s\n", cli.error().c_str());
    log_shutdown();
    return 2;
  }
  if (cli->lang && *cli->lang != "en" && *cli->lang != "auto")
    LARP_LOG(Warn, "larp", "--lang: this build has the English texts only", log_arg("lang", std::string_view(*cli->lang)));
  int code = 0;
  switch (cli->command) {
    case app::Command::Help:
      std::fputs(std::string(app::usage()).c_str(), stdout);
      break;
    case app::Command::Version:
      std::printf("%s %s - larp 0.1.0 (C++)\n%s\n", std::string(app::edition::kName).c_str(),
                  app::edition::build().c_str(), std::string(app::edition::kNote).c_str());
      break;
    case app::Command::NotPorted:
      std::fprintf(stderr, "error: the command '%s' is not in the C++ build yet (use the Rust larp)\n",
                   cli->name.c_str());
      code = 2;
      break;
    case app::Command::Config:
      code = show_config();
      break;
    case app::Command::Run: {
      // The Rust reads the driver's shader heap here (nvprofile.rs), gives
      // the process its mod alias (host_name.rs), and after the menu's
      // choices checks the machine (advisor.rs) and loads mods (mods.rs);
      // none of the four is in the C++ build.
      app::RunArgs run = cli->run;
      // The first lines of a play.log: which build, and which edition.
      std::printf("larp build %s\n%s\n", app::edition::build().c_str(), std::string(app::edition::kNote).c_str());
      std::fflush(stdout);
      // The start options chosen in the settings menu, where the environment
      // and the command line leave them.
      const auto [stream, card] = app::start::menu_choices(
          Path(std::u8string(run.exe.begin(), run.exe.end())), run.stream_budget, run.card_budget);
      run.stream_budget = stream;
      run.card_budget = card;
      code = app::run(run);
      break;
    }
  }
  std::fflush(stdout);
  log_shutdown();
  return code;
}
