// boxlogin1: a stand-in for systemd-logind's org.freedesktop.login1 service. Plasma's shutdown/logout code only talks
// to logind; without it Plasma logs "Could not load a session backend". There is no systemd or elogind here (and
// no VT or seat), so this answers just what Plasma asks:
//   * CanPowerOff / CanReboot: "yes". Both end the desktop session (KWin is stopped, which ends Plasma and Box's screen).
//   * Suspend and hibernate: "na" (Android decides that, not the desktop).
//   * ListInhibitors: none. Inhibit: hands back an fd so a program holding a "lock" is satisfied.
// It runs on the same private bus as the session, which start-kde.sh also uses as the "system" bus.
#define _GNU_SOURCE
#include <dbus/dbus.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define IFACE "org.freedesktop.login1.Manager"
#define PATH "/org/freedesktop/login1"

static void end_session(const char *why) {
    fprintf(stderr, "boxlogin1: %s requested; stopping the desktop\n", why);
    fflush(stderr);
    pid_t pid = fork();
    if (pid == 0) {
        execlp("pkill", "pkill", "-TERM", "kwin_wayland", (char *)NULL);
        _exit(127);
    }
}

static void reply_string(DBusConnection *c, DBusMessage *m, const char *s) {
    DBusMessage *r = dbus_message_new_method_return(m);
    dbus_message_append_args(r, DBUS_TYPE_STRING, &s, DBUS_TYPE_INVALID);
    dbus_connection_send(c, r, NULL);
    dbus_message_unref(r);
}

static void reply_empty(DBusConnection *c, DBusMessage *m) {
    DBusMessage *r = dbus_message_new_method_return(m);
    dbus_connection_send(c, r, NULL);
    dbus_message_unref(r);
}

static void reply_error(DBusConnection *c, DBusMessage *m, const char *name, const char *text) {
    DBusMessage *r = dbus_message_new_error(m, name, text);
    dbus_connection_send(c, r, NULL);
    dbus_message_unref(r);
}

static DBusHandlerResult handle(DBusConnection *c, DBusMessage *m, void *data) {
    (void)data;
    if (dbus_message_get_type(m) != DBUS_MESSAGE_TYPE_METHOD_CALL) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    const char *iface = dbus_message_get_interface(m), *member = dbus_message_get_member(m);
    if (!member) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    if (iface && !strcmp(iface, "org.freedesktop.DBus.Properties")) {
        DBusMessage *r = dbus_message_new_method_return(m);
        DBusMessageIter it, v, d;
        dbus_message_iter_init_append(r, &it);
        if (!strcmp(member, "Get")) {
            dbus_bool_t f = FALSE;
            dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "b", &v);
            dbus_message_iter_append_basic(&v, DBUS_TYPE_BOOLEAN, &f);
            dbus_message_iter_close_container(&it, &v);
        } else if (!strcmp(member, "GetAll")) {
            dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &d);
            dbus_message_iter_close_container(&it, &d);
        }
        dbus_connection_send(c, r, NULL);
        dbus_message_unref(r);
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (iface && !strcmp(iface, "org.freedesktop.DBus.Introspectable")) {
        const char *xml = "<node><interface name=\"" IFACE "\"/></node>";
        reply_string(c, m, xml);
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (iface && strcmp(iface, IFACE)) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    if (!strcmp(member, "CanPowerOff") || !strcmp(member, "CanReboot")) reply_string(c, m, "yes");
    else if (!strncmp(member, "Can", 3)) reply_string(c, m, "na");   // suspend, hibernate, hybrid sleep...
    else if (!strcmp(member, "PowerOff") || !strcmp(member, "Reboot")) { reply_empty(c, m); end_session(member); }
    else if (!strcmp(member, "Suspend") || !strcmp(member, "Hibernate") || !strcmp(member, "HybridSleep") ||
             !strcmp(member, "SuspendThenHibernate"))
        reply_error(c, m, "org.freedesktop.DBus.Error.NotSupported", "Not available here");
    else if (!strcmp(member, "ListInhibitors")) {
        DBusMessage *r = dbus_message_new_method_return(m);
        DBusMessageIter it, a;
        dbus_message_iter_init_append(r, &it);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "(ssssuu)", &a);
        dbus_message_iter_close_container(&it, &a);
        dbus_connection_send(c, r, NULL);
        dbus_message_unref(r);
    } else if (!strcmp(member, "Inhibit")) {
        int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
        DBusMessage *r = dbus_message_new_method_return(m);
        dbus_message_append_args(r, DBUS_TYPE_UNIX_FD, &fd, DBUS_TYPE_INVALID);
        dbus_connection_send(c, r, NULL);
        dbus_message_unref(r);
        close(fd);
    } else
        reply_error(c, m, "org.freedesktop.DBus.Error.UnknownMethod", member);
    return DBUS_HANDLER_RESULT_HANDLED;
}

int main(void) {
    signal(SIGCHLD, SIG_IGN);
    const char *addr = getenv("DBUS_SYSTEM_BUS_ADDRESS");
    if (!addr) addr = getenv("DBUS_SESSION_BUS_ADDRESS");
    if (!addr) { fprintf(stderr, "boxlogin1: no bus address\n"); return 1; }
    DBusError err;
    dbus_error_init(&err);
    DBusConnection *c = dbus_connection_open(addr, &err);
    if (!c || !dbus_bus_register(c, &err)) { fprintf(stderr, "boxlogin1: %s\n", err.message ? err.message : "cannot connect"); return 1; }
    int r = dbus_bus_request_name(c, "org.freedesktop.login1", DBUS_NAME_FLAG_REPLACE_EXISTING, &err);
    if (r != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) { fprintf(stderr, "boxlogin1: name not acquired (%d)\n", r); return 1; }
    dbus_connection_add_filter(c, handle, NULL, NULL);
    fprintf(stderr, "boxlogin1: ready\n");
    while (dbus_connection_read_write_dispatch(c, -1)) {}
    return 0;
}
