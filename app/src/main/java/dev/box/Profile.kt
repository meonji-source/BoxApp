package dev.box

/**
 * Who the installed system is set up for. Only these four are stored; the password is typed when needed and
 * used once. [username] empty means no extra account (root only, as before).
 */
data class Profile(
    val hostname: String = "box",
    val username: String = "",
    val timezone: String = "UTC",
    val keyboard: String = "us",
)

/** What is accepted for each field, and the commands that apply a [Profile] inside the system. */
object ProfileRules {
    private val TZ = Regex("[A-Za-z0-9_+-]+(/[A-Za-z0-9_+-]+){0,2}")

    fun hostname(s: String): String =
        s.trim().lowercase().replace(Regex("[\\s_]+"), "-").replace(Regex("[^a-z0-9-]"), "").trim('-').take(63).ifEmpty { "box" }

    /** A Linux login name: starts with a letter or underscore, then letters, digits, `_` or `-`. */
    fun username(s: String): String {
        val t = s.trim().lowercase().replace(Regex("[^a-z0-9_-]"), "")
        val i = t.indexOfFirst { it in 'a'..'z' || it == '_' }
        val name = if (i < 0) "" else t.substring(i).take(32)
        return if (name == "root") "" else name
    }

    fun timezone(s: String): String = s.trim().takeIf { it.matches(TZ) && !it.contains("..") } ?: "UTC"

    /** An XKB layout name such as us, gb, de, fr, es, jp. */
    fun keyboard(s: String): String = s.trim().lowercase().replace(Regex("[^a-z0-9_]"), "").take(12).let { if (it.length >= 2) it else "us" }

    fun clean(p: Profile) = Profile(hostname(p.hostname), username(p.username), timezone(p.timezone), keyboard(p.keyboard))

    /** Single-quotes [s] for a POSIX shell. */
    fun shQuote(s: String) = "'" + s.replace("'", "'\\''") + "'"

    /** Where the password is handed to `chpasswd` inside the system; never put on a command line or in the log. */
    const val PASSWORD_FILE = "/tmp/.box-pw"

    /** The account whose password is set: the new user, or root when there is none. */
    fun passwordTarget(p: Profile) = p.username.ifEmpty { "root" }

    /** Commands for the guest shell, in order. [hasPassword] adds the `chpasswd` step (the file is written separately). */
    fun setupCommands(p: Profile, hasPassword: Boolean, glibc: Boolean = false): List<String> {
        val h = shQuote(p.hostname)
        val out = ArrayList<String>()
        out.add("echo $h > /etc/hostname; (hostname $h 2>/dev/null || true); sed -i '/^127\\.0\\.1\\.1 /d' /etc/hosts 2>/dev/null; echo \"127.0.1.1 \$(cat /etc/hostname)\" >> /etc/hosts")
        if (p.timezone != "UTC") {
            val z = "/usr/share/zoneinfo/${p.timezone}"
            out.add("if [ -f $z ]; then cp -f $z /etc/localtime && echo ${shQuote(p.timezone)} > /etc/timezone && echo 'timezone ${p.timezone}'; else echo 'timezone ${p.timezone} not found, left at UTC'; fi")
        }
        if (p.username.isNotEmpty()) {
            val u = p.username
            if (glibc) out.add("id $u >/dev/null 2>&1 || useradd -m -s /bin/bash $u; for g in sudo video audio input render; do getent group \$g >/dev/null && usermod -aG \$g $u; done; id $u")
            else out.add("id $u >/dev/null 2>&1 || adduser -D -s /bin/sh $u; for g in wheel video audio input; do addgroup $u \$g 2>/dev/null; done; id $u")
        }
        if (hasPassword) out.add("chpasswd < $PASSWORD_FILE; rm -f $PASSWORD_FILE; echo 'password set for ${passwordTarget(p)}'")
        return out
    }
}
