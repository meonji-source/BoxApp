# boxd

A small service supervisor that reads systemd unit files. Real systemd needs to be PID 1 and root; boxd runs as an ordinary
process inside the proot system and provides the commands you'd expect.

    systemctl start|stop|restart|reload|status|enable|disable|is-active|is-enabled|list-units|list-unit-files|cat|mask|show|poweroff
    journalctl -u NAME [-n N] [-f] [-o cat]

Supported: `Type=simple|forking|oneshot`, `ExecStart/Pre/Post/Stop/Reload`, `Restart=` and `RestartSec=`, start limits,
`Environment`, `EnvironmentFile`, `WorkingDirectory`, `User`/`Group`, `KillMode`, `TimeoutStart/StopSec`,
`Requires/Wants/After/Conflicts`, `WantedBy`/`RequiredBy` (enable creates the `.wants` links), templates (`foo@.service`),
masking, and `multi-user.target` at boot. Unsupported keys are listed as "Ignored" in `systemctl status`.
Not supported: cgroups, sockets/timers, namespaces and sandboxing options, D-Bus.

The Android app runs `boxd daemon` in a foreground service (Services tab). Logs: `/var/log/boxd/<unit>.log`.

Test: `cargo test` and `sh tests/integration.sh target/debug/boxd`.
