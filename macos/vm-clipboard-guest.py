"""Read new X11 CLIPBOARD events in the Ubuntu demo, never PRIMARY or old text."""
import base64
import ctypes as c
import os
import socket
import sys
from gi.repository import GLib

if socket.gethostname() != 'scopefs-demo' or os.getuid() == 0:
    raise SystemExit('Nur als unprivilegierter Benutzer in der ScopeFS-Demo starten.')

testing = sys.argv[1:] == ['--test']
selection = b'CLIPBOARD'
if testing:
    selection = b'SCOPEFS_TEST_%d' % os.getpid()
    # Independent X11 client on a private selection. Never replace user data.
    r, w = os.pipe()
    child = os.fork()
    if child == 0:
        os.close(w)
        if not os.read(r, 1):
            os._exit(1)
        os.close(r)
    else:
        os.close(r)

# GTK 3 is installed in the offline demo without GTK's Python typelib.
gtk = c.CDLL('libgtk-3.so.0')
ptr = c.c_void_p
gtk.gtk_init_check.argtypes = [ptr, ptr]
if not gtk.gtk_init_check(None, None):
    raise SystemExit('Der Desktop der Demo ist nicht erreichbar.')
gtk.gdk_atom_intern.argtypes = [c.c_char_p, c.c_int]
gtk.gdk_atom_intern.restype = ptr
gtk.gtk_clipboard_get.argtypes = [ptr]
gtk.gtk_clipboard_get.restype = ptr
board = gtk.gtk_clipboard_get(gtk.gdk_atom_intern(selection, 0))
loop = GLib.MainLoop()

if testing and child == 0:
    gtk.gtk_clipboard_set_text.argtypes = [ptr, c.c_char_p, c.c_int]
    gtk.gtk_clipboard_set_text(board, 'ScopeFS · Grüße\nZeile 2 🐧'.encode(), -1)
    GLib.timeout_add(1250, loop.quit)
    loop.run()
    os._exit(0)

generation = 0
secret_target = gtk.gdk_atom_intern(b'application/x-scopefs-secret', 0)
gtk.gtk_clipboard_wait_is_target_available.argtypes = [ptr, ptr]
gtk.gtk_clipboard_wait_is_target_available.restype = c.c_int


@c.CFUNCTYPE(None, ptr, c.c_char_p, ptr)
def received(clipboard, text, ticket):
    if ticket == generation and text and len(text) <= 1024 * 1024:
        try:
            # GTK may process another owner change while resolving targets.
            secret = gtk.gtk_clipboard_wait_is_target_available(clipboard, secret_target)
            if ticket == generation:
                print(('SECRET ' if secret else 'TEXT ') + base64.b64encode(text).decode('ascii'), flush=True)
        except BrokenPipeError:
            loop.quit()


gtk.gtk_clipboard_request_text.argtypes = [ptr, type(received), ptr]


@c.CFUNCTYPE(None, ptr, ptr, ptr)
def changed(clipboard, event, data):
    global generation
    generation += 1
    gtk.gtk_clipboard_request_text(clipboard, received, generation)


def disconnected(*unused):
    loop.quit()
    return False


gtk.g_signal_connect_data.argtypes = [ptr, c.c_char_p, type(changed), ptr, ptr, c.c_int]
gtk.g_signal_connect_data.restype = c.c_ulong
if not gtk.g_signal_connect_data(board, b'owner-change', changed, None, None, 0):
    raise SystemExit('Die Zwischenablage ist nicht verfügbar.')
GLib.io_add_watch(0, GLib.IO_IN | GLib.IO_HUP | GLib.IO_ERR, disconnected)
print('READY', flush=True)
if testing:
    os.write(w, b'1')
    os.close(w)
    GLib.child_watch_add(GLib.PRIORITY_DEFAULT, child, disconnected)
loop.run()
