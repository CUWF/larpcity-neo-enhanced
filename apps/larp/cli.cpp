#include "cli.h"

#include <array>
#include <charconv>

namespace larp::app {

namespace {

constexpr std::array<std::string_view, 6> kRustOnly = {"inspect",     "census",    "lib-exports",
                                                       "shader-info", "translate", "nvprofile"};

std::unexpected<std::string> fail(std::string text) { return std::unexpected<std::string>(std::move(text)); }

std::expected<u64, std::string> megabytes(std::string_view flag, std::string_view value) {
  u64 n = 0;
  const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), n);
  if (ec != std::errc{} || end != value.data() + value.size() || value.empty())
    return fail("error: invalid value '" + std::string(value) + "' for '" + std::string(flag) + " <MB>'");
  return n;
}

}  // namespace

std::string_view usage() noexcept {
  return "Run an Xbox Series title natively on Windows\n"
         "\n"
         "Usage: larp <COMMAND>\n"
         "\n"
         "Commands:\n"
         "  run     Prepare, map and bind a title executable; with --execute, run it\n"
         "          larp run <EXE> [--unimplemented <trap|zero>] [--strict] [--execute]\n"
         "                   [--console <series-x|series-s>] [--stream-budget <MB>]\n"
         "                   [--card-budget <MB>] [-- <TITLE_ARGS>...]\n"
         "  config  Show the paths the environment gives (LARP_GAME_DIR, LARP_CACHE_DIR,\n"
         "          LARP_DATA_DIR) and check them\n"
         "\n"
         "Options:\n"
         "  -h, --help     Print help\n"
         "  -V, --version  Print version\n";
}

std::expected<Cli, std::string> parse(std::span<const std::string> args) {
  Cli cli;
  if (args.empty()) return fail("error: no command given\n\n" + std::string(usage()));
  const std::string_view command = args[0];
  if (command == "--help" || command == "-h" || command == "help") return cli;
  if (command == "--version" || command == "-V") {
    cli.command = Command::Version;
    return cli;
  }
  if (command == "config") {
    if (args.size() > 1) return fail("error: unexpected argument '" + args[1] + "' found");
    cli.command = Command::Config;
    return cli;
  }
  for (const std::string_view rust : kRustOnly) {
    if (command == rust) {
      cli.command = Command::NotPorted;
      cli.name = std::string(command);
      return cli;
    }
  }
  if (command != "run") return fail("error: unrecognized subcommand '" + std::string(command) + "'");

  cli.command = Command::Run;
  RunArgs& run = cli.run;
  bool have_exe = false;
  for (usize i = 1; i < args.size(); ++i) {
    std::string_view arg = args[i];
    if (arg == "--") {
      run.title_args.assign(args.begin() + static_cast<std::ptrdiff_t>(i) + 1, args.end());
      break;
    }
    if (arg.starts_with("--")) {
      // `--flag value` or `--flag=value`.
      std::optional<std::string_view> inline_value;
      if (const usize eq = arg.find('='); eq != std::string_view::npos) {
        inline_value = arg.substr(eq + 1);
        arg = arg.substr(0, eq);
      }
      const auto value = [&]() -> std::expected<std::string_view, std::string> {
        if (inline_value) return *inline_value;
        if (i + 1 >= args.size())
          return fail("error: a value is required for '" + std::string(arg) + "' but none was supplied");
        return std::string_view(args[++i]);
      };
      const auto no_value = [&]() -> std::expected<void, std::string> {
        if (inline_value) return fail("error: unexpected value for '" + std::string(arg) + "'");
        return {};
      };
      if (arg == "--strict") {
        if (auto ok = no_value(); !ok) return fail(ok.error());
        run.strict = true;
      } else if (arg == "--execute") {
        if (auto ok = no_value(); !ok) return fail(ok.error());
        run.execute = true;
      } else if (arg == "--unimplemented") {
        const auto v = value();
        if (!v) return fail(v.error());
        if (*v == "trap") {
          run.unimplemented = Unimplemented::Trap;
        } else if (*v == "zero") {
          run.unimplemented = Unimplemented::Zero;
        } else {
          return fail("error: invalid value '" + std::string(*v) +
                      "' for '--unimplemented <UNIMPLEMENTED>'\n  [possible values: trap, zero]");
        }
      } else if (arg == "--console") {
        const auto v = value();
        if (!v) return fail(v.error());
        if (*v == "series-x") {
          run.console = ConsoleArg::SeriesX;
        } else if (*v == "series-s") {
          run.console = ConsoleArg::SeriesS;
        } else {
          return fail("error: invalid value '" + std::string(*v) +
                      "' for '--console <CONSOLE>'\n  [possible values: series-x, series-s]");
        }
      } else if (arg == "--stream-budget" || arg == "--card-budget") {
        const auto v = value();
        if (!v) return fail(v.error());
        const auto mb = megabytes(arg, *v);
        if (!mb) return fail(mb.error());
        (arg == "--stream-budget" ? run.stream_budget : run.card_budget) = *mb;
      } else {
        return fail("error: unexpected argument '" + std::string(arg) + "' found");
      }
      continue;
    }
    if (have_exe) return fail("error: unexpected argument '" + std::string(arg) + "' found");
    run.exe = std::string(arg);
    have_exe = true;
  }
  if (!have_exe) return fail("error: the following required arguments were not provided:\n  <EXE>");
  return cli;
}

}  // namespace larp::app
