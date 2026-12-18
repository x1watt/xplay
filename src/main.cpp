#include <cstdio>
#include <string>

#include "app.h"

int main(int argc, char** argv) {
  Options opts;
  std::string error;
  if (!parse_args(argc, argv, opts, error)) {
    fprintf(stderr, "xplay: %s\n", error.c_str());
    print_usage(stderr);
    return 2;
  }
  if (opts.show_help) {
    print_usage(stdout);
    return 0;
  }
  if (opts.show_version) {
    printf("xplay 0.1.0\n");
    return 0;
  }
  try {
    return run_app(opts);
  } catch (const std::exception& e) {
    fprintf(stderr, "xplay: %s\n", e.what());
    return 1;
  } catch (...) {
    fprintf(stderr, "xplay: unexpected error\n");
    return 1;
  }
}
