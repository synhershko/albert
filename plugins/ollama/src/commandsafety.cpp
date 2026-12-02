#include "commandsafety.h"
#include <QRegularExpression>
#include <QSet>
using namespace Qt::StringLiterals;

QString checkCommandSafety(const QString &command)
{
    const QString cmd = command.trimmed();

    if (cmd.isEmpty())
        return {};
    if (cmd.size() > 400)
        return u"command too long"_s;
    if (cmd.contains(u'\n') || cmd.contains(u'\r'))
        return u"multi-line commands are not allowed"_s;

    // Constructs that hide or redirect what is really executed or overwritten.
    static const QRegularExpression forbidden_patterns[] = {
        QRegularExpression(uR"(\$\(|`)"_s),                       // command substitution
        QRegularExpression(uR"((^|[^&0-9])>>?\s*[^&\s])"_s),      // output redirection to files
        QRegularExpression(uR"(\|\s*(sudo\s+)?(ba|z|da|k)?sh\b)"_s),  // pipe into a shell
        QRegularExpression(uR"(\|\s*(python|perl|ruby|node)\w*\b)"_s),// pipe into interpreter
        QRegularExpression(uR"(:\s*\(\s*\)\s*\{)"_s),             // fork bomb
        QRegularExpression(uR"(/dev/(sd|nvme|hd|vd|mmcblk|disk))"_s),
        QRegularExpression(uR"(\brm\b[^;&|]*\s-\w*[rRf])"_s),
        QRegularExpression(uR"(\bfind\b[^;&|]*(-delete|-exec|-ok))"_s),
        QRegularExpression(uR"(\bgit\s+(push\s+.*(-f|--force)|reset\s+--hard|clean\s+.*-\w*f|checkout\s+--\s))"_s),
        QRegularExpression(uR"(\b(chmod|chown|chgrp)\b[^;&|]*\s-\w*R)"_s),
        QRegularExpression(uR"(\bkill\b[^;&|]*\s-?9?\s*-1\b)"_s),
        QRegularExpression(uR"(\b(docker|podman)\s+(system|volume|image|container)\s+prune)"_s),
        QRegularExpression(uR"(\bsystemctl\s+(stop|disable|mask|kill|poweroff|reboot|halt))"_s),
        QRegularExpression(uR"(\bcrontab\s+-r)"_s),
    };
    for (const auto &re : forbidden_patterns)
        if (re.match(cmd).hasMatch())
            return u"matches a blocked pattern"_s;

    // Programs that are destructive, privileged or system-altering by nature.
    static const QSet<QString> denied = {
        u"sudo"_s, u"su"_s, u"doas"_s, u"pkexec"_s, u"run0"_s,
        u"rm"_s, u"rmdir"_s, u"shred"_s, u"unlink"_s, u"truncate"_s, u"srm"_s, u"trash"_s,
        u"dd"_s, u"mkfs"_s, u"fdisk"_s, u"sfdisk"_s, u"parted"_s, u"wipefs"_s, u"mkswap"_s,
        u"mount"_s, u"umount"_s, u"losetup"_s, u"cryptsetup"_s,
        u"shutdown"_s, u"reboot"_s, u"halt"_s, u"poweroff"_s, u"init"_s, u"telinit"_s,
        u"kill"_s, u"killall"_s, u"pkill"_s,
        u"passwd"_s, u"useradd"_s, u"userdel"_s, u"usermod"_s, u"groupdel"_s, u"visudo"_s,
        u"iptables"_s, u"nft"_s, u"ufw"_s, u"firewall-cmd"_s,
        u"eval"_s, u"exec"_s, u"source"_s, u"."_s, u"xargs"_s, u"nohup"_s, u"at"_s, u"crontab"_s,
        u"apt"_s, u"apt-get"_s, u"dpkg"_s, u"dnf"_s, u"yum"_s, u"pacman"_s, u"snap"_s, u"zypper"_s,
        u"ln"_s, u"mv"_s, u"tee"_s, u"sed"_s /* -i */, u"chmod"_s, u"chown"_s, u"chgrp"_s,
    };

    // Split into simple commands and check each one's program name.
    static const QRegularExpression separators(uR"(\|\||&&|;|\||&)"_s);
    static const QRegularExpression env_assign(uR"(^\w+=\S*$)"_s);
    const auto segments = cmd.split(separators, Qt::SkipEmptyParts);
    for (const auto &segment : segments)
    {
        auto words = segment.trimmed().split(QRegularExpression(uR"(\s+)"_s), Qt::SkipEmptyParts);
        while (!words.isEmpty() && env_assign.match(words.first()).hasMatch())
            words.removeFirst();
        if (words.isEmpty())
            continue;

        QString prog = words.first();
        prog = prog.mid(prog.lastIndexOf(u'/') + 1);  // strip path, so /bin/rm is caught too

        if (prog == u"curl"_s || prog == u"wget"_s)
        {
            // Allow plain fetches to stdout only; block uploads and file writes.
            static const QRegularExpression bad(uR"((^|\s)(-o|-O|-T|-d|-F|-X|--data\S*|--upload-file|--output|--post\S*|--form)\b)"_s);
            if (bad.match(segment).hasMatch() || prog == u"wget"_s)
                return u"network commands that write files or upload are blocked"_s;
            continue;
        }
        if (denied.contains(prog))
            return u"'%1' is blocked"_s.arg(prog);
    }

    return {};
}
