// Forward new CLIPBOARD events only. Never read an old selection or PRIMARY.
#include <gtk/gtk.h>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

namespace {
guint generation;
GdkAtom secretTarget;
int testStatus = 1;

void received(GtkClipboard *board, const gchar *text, gpointer data) {
  const auto ticket = GPOINTER_TO_UINT(data);
  if (ticket != generation || !text || !*text)
    return;
  auto size = std::strlen(text);
  if (size > 1024 * 1024)
    return;
  // GTK may process another owner change while resolving the secret marker.
  bool secret = gtk_clipboard_wait_is_target_available(board, secretTarget);
  if (ticket != generation)
    return;
  gchar *encoded = g_base64_encode(reinterpret_cast<const guchar *>(text), size);
  if (std::printf("%s %s\n", secret ? "SECRET" : "TEXT", encoded) < 0 ||
      std::fflush(stdout) != 0)
    gtk_main_quit();
  g_free(encoded);
}

void changed(GtkClipboard *board, GdkEventOwnerChange *, gpointer) {
  gtk_clipboard_request_text(board, received, GUINT_TO_POINTER(++generation));
}

gboolean done(gpointer) {
  gtk_main_quit();
  return G_SOURCE_REMOVE;
}

gboolean disconnected(GIOChannel *, GIOCondition, gpointer) { return done(nullptr); }

void finished(GPid, gint status, gpointer) {
  if (WIFEXITED(status))
    testStatus = WEXITSTATUS(status);
  gtk_main_quit();
}
} // namespace

int main(int argc, char **argv) {
  if (getuid() == 0 || geteuid() != getuid() || std::strcmp(g_get_host_name(), "scopefs-demo") ||
      std::strcmp(g_get_user_name(), "demo") || std::strcmp(g_get_home_dir(), "/home/demo")) {
    std::fputs("Nur als unprivilegierter Benutzer in der ScopeFS-Demo starten.\n", stderr);
    return 1;
  }
  std::signal(SIGPIPE, SIG_IGN);
  bool testing = argc == 2 && !std::strcmp(argv[1], "--test");
  if (!testing && argc != 1)
    return 2;
  std::string selection = "CLIPBOARD";
  int ready[2] = {-1, -1};
  pid_t child = -1;
  if (testing) {
    // Independent X11 clients on a private atom. Never replace user data.
    selection = "SCOPEFS_TEST_" + std::to_string(getpid());
    if (pipe(ready) || (child = fork()) < 0)
      return 1;
    close(ready[child == 0 ? 1 : 0]);
    if (child == 0) {
      char byte;
      if (read(ready[0], &byte, 1) != 1)
        return 1;
      close(ready[0]);
    }
  }
  if (!gtk_init_check(nullptr, nullptr)) {
    std::fputs("Der Desktop der Demo ist nicht erreichbar.\n", stderr);
    return 1;
  }
  auto *board = gtk_clipboard_get(gdk_atom_intern(selection.c_str(), false));
  if (child == 0) {
    gtk_clipboard_set_text(board, "ScopeFS · Grüße\nZeile 2 🐧", -1);
    g_timeout_add(1250, done, nullptr);
    gtk_main();
    return 0;
  }
  secretTarget = gdk_atom_intern("application/x-scopefs-secret", false);
  if (!g_signal_connect(board, "owner-change", G_CALLBACK(changed), nullptr))
    return 1;
  auto *input = g_io_channel_unix_new(STDIN_FILENO);
  g_io_add_watch(input, GIOCondition(G_IO_IN | G_IO_HUP | G_IO_ERR), disconnected, nullptr);
  g_io_channel_unref(input);
  std::puts("READY");
  std::fflush(stdout);
  if (testing) {
    g_child_watch_add(child, finished, nullptr);
    if (write(ready[1], "1", 1) != 1)
      return 1;
    close(ready[1]);
  }
  gtk_main();
  return testing ? testStatus : 0;
}
