#include "Settings.h"
#include "Strings.h"
#include "Volume.h"
#include <Alert.h>
#include <AppFileInfo.h>
#include <Application.h>
#include <Button.h>
#include <CheckBox.h>
#include <ControlLook.h>
#include <Entry.h>
#include <File.h>
#include <LayoutBuilder.h>
#include <ListView.h>
#include <Message.h>
#include <Messenger.h>
#include <Roster.h>
#include <ScrollView.h>
#include <StringView.h>
#include <TextControl.h>
#include <TextView.h>
#include <Window.h>
#include <algorithm>
#include <atomic>
#include <thread>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <OS.h>
#include <image.h>
namespace {
constexpr uint32 Scan = 'rscn', ScanAll = 'rsal', Configure = 'rcfg', Save = 'rsav', Select = 'rsel', Done = 'rdon';
constexpr uint32 FavoriteSelect = 'rfsl', FavoriteOpen = 'rfop', FavoriteAdd = 'rfad', FavoriteRemove = 'rfrm';
}
namespace rsmb {
bool Mounted()
{
    struct stat a { }, b { };
    return stat(rsmb::MountPoint, &a) == 0 && stat("/", &b) == 0 && a.st_dev != b.st_dev;
}
int RunCommand(const std::vector<std::string>& args, int timeoutMs)
{
    std::vector<char*> a;
    for (auto& s : args)
        a.push_back(const_cast<char*>(s.c_str()));
    a.push_back(nullptr);
    pid_t pid;
    int e = posix_spawn(&pid, a[0], nullptr, nullptr, a.data(), environ);
    if (e)
        return e;
    bigtime_t deadline = timeoutMs < 0 ? B_INFINITE_TIMEOUT : system_time() + bigtime_t(timeoutMs) * 1000;
    int status;
    for (;;) {
        pid_t r = waitpid(pid, &status, timeoutMs < 0 ? 0 : WNOHANG);
        if (r == pid)
            break;
        if (r < 0) {
            if (errno != EINTR)
                return errno;
            continue;
        }
        if (system_time() >= deadline) {
            kill(pid, SIGKILL); // a stuck mount or unmount: the caller must not hang with it
            return ETIMEDOUT;
        }
        snooze(50000);
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
team_id VolumeServer()
{
    port_info info;
    if (get_port_info(find_port("_userlandfs_rsmb_volume"), &info) == B_OK)
        return info.team;
    return -1;
}
int MountVolume(int timeoutMs)
{
    if (Mounted())
        return 0;
    if (mkdir(rsmb::MountPoint, 0755) != 0 && errno != EEXIST)
        return errno;
    // The app-private runtime sits next to this program, wherever it is installed.
    std::string program = rsmb::ProgramPath();
    std::string privateServer = program.substr(0, program.rfind('/') + 1) + "userlandfs_server";
    const char* server = privateServer.c_str();
    if (access(server, X_OK) != 0)
        server = "/boot/system/servers/userlandfs_server";
    if (find_port("_userlandfs_rsmb_volume") < 0) {
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/boot/home/config/settings/RSMB-mount.log",
            O_WRONLY | O_CREAT | O_TRUNC, 0600);
        posix_spawn_file_actions_adddup2(&actions, STDOUT_FILENO, STDERR_FILENO);
        char* args[] = { const_cast<char*>(server), const_cast<char*>("rsmb_volume"), nullptr };
        pid_t pid;
        int e = posix_spawn(&pid, server, &actions, nullptr, args, environ);
        posix_spawn_file_actions_destroy(&actions);
        if (e)
            return e;
        for (int i = 0; i < 100 && find_port("_userlandfs_rsmb_volume") < 0; ++i) {
            int status;
            if (waitpid(pid, &status, WNOHANG) == pid)
                return 1;
            snooze(100000);
        }
        if (find_port("_userlandfs_rsmb_volume") < 0)
            return 1;
    }
    return RunCommand({ "/boot/system/bin/mount", "-t", "userlandfs", "-p", "rsmb_volume", rsmb::MountPoint },
        timeoutMs);
}
int StopVolume()
{
    if (Mounted()) {
        int e = RunCommand({ "/boot/system/bin/unmount", rsmb::MountPoint });
        if (e)
            return e;
    }
    team_id team = VolumeServer();
    if (team >= 0) {
        BMessenger server(nullptr, team);
        server.SendMessage(B_QUIT_REQUESTED);
        for (int i = 0; i < 50 && find_port("_userlandfs_rsmb_volume") >= 0; ++i)
            snooze(100000);
        if (find_port("_userlandfs_rsmb_volume") >= 0)
            return 1;
    }
    return 0;
}
} // namespace rsmb
namespace {
using rsmb::MountVolume;
using rsmb::Mounted;
using rsmb::StopVolume;
enum { Opened = 0, OpenOff, OpenSave, OpenMount, OpenUnreachable, OpenDenied, OpenTracker };
// Opens a favorite in Tracker. A favorite saved with a user switches its server
// to that login first (the volume has one per server); one saved without a user
// uses whatever login its server has. The volume is mounted when needed, and
// the share checked from a child process, so a server that does not answer
// leaves the caller waiting 30 seconds at most.
int OpenFavorite(const rsmb::Favorite& f)
{
    auto s = rsmb::Load();
    if (!s.enabled)
        return OpenOff;
    auto it = std::find_if(s.servers.begin(), s.servers.end(),
        [&](const rsmb::Server& r) { return r.host == f.host; });
    bool changed = false;
    if (it == s.servers.end()) {
        s.servers.push_back({ f.host, f.user, f.domain, f.share });
        changed = true;
    } else if (!f.user.empty() && (it->user != f.user || it->domain != f.domain)) {
        it->user = f.user;
        it->domain = f.domain;
        changed = true;
    }
    if (changed && rsmb::Save(s))
        return OpenSave;
    if (!Mounted() && MountVolume(20000))
        return OpenMount;
    std::string path = std::string(rsmb::MountPoint) + "/" + f.host;
    if (!f.share.empty())
        path += "/" + f.share;
    int r = rsmb::ProbePath(path, f.share.empty(), 30000);
    if (r == rsmb::kProbeDenied)
        return OpenDenied;
    if (r != rsmb::kProbeOk)
        return OpenUnreachable;
    entry_ref ref;
    if (get_ref_for_path(path.c_str(), &ref) != B_OK)
        return OpenTracker;
    BMessenger tracker("application/x-vnd.Be-TRAK");
    BMessage open(B_REFS_RECEIVED);
    open.AddRef("refs", &ref);
    return tracker.SendMessage(&open) == B_OK ? Opened : OpenTracker;
}
BString OpenText(int result, const std::string& name)
{
    static const char* const texts[] = {
        "Opened %s in Tracker.",
        "R SMB is turned off. Turn it on in Preferences > Network > R SMB.",
        "Could not save the favorites.",
        "The R SMB volume could not be mounted. See ~/config/settings/RSMB-mount.log.",
        "%s did not answer. Check that it is turned on and on this network.",
        "%s refused the login. Select it, enter the password and add it to favorites again.",
        "Could not open %s in Tracker.",
    };
    BString text;
    text.SetToFormat(rsmb::T(texts[result >= 0 && result <= OpenTracker ? result : OpenTracker]), name.c_str());
    return text;
}
int SetEnabled(bool enabled)
{
    auto s = rsmb::Load();
    bool was = s.enabled;
    s.enabled = enabled;
    // Saved before unmounting, so RSMB --watch does not mount it again meanwhile.
    if (rsmb::Save(s))
        return 1;
    if (enabled)
        return MountVolume();
    // A busy volume stays mounted and enabled, and reports failure.
    int e = StopVolume();
    if (e && was) {
        s.enabled = true;
        rsmb::Save(s);
    }
    return e;
}
class Window : public BWindow {
    BListView* servers;
    BScrollView* serversScroll;
    BListView* favorites;
    BTextControl *address, *user, *password, *domain, *name;
    BCheckBox* reconnect;
    BButton *find, *findAll, *save, *addFavorite, *removeFavorite, *connect;
    BStringView* status;
    rsmb::Settings settings;
    std::thread worker;
    std::atomic<bool> cancel { false };
    bool busy = false;
    void Reload()
    {
        settings = rsmb::Load();
        while (auto* item = servers->RemoveItem(int32(0)))
            delete item;
        // As wide as Network preferences' list, wider for long names such as "name.local".
        float width = servers->StringWidth("Someones-MacBook-Air-2.local");
        for (auto& s : settings.servers) {
            servers->AddItem(new BStringItem(s.host.c_str()));
            width = std::max(width, servers->StringWidth(s.host.c_str()));
        }
        serversScroll->SetExplicitMinSize(BSize(width + be_control_look->DefaultLabelSpacing() * 3
                + B_V_SCROLL_BAR_WIDTH, B_SIZE_UNSET));
        while (auto* item = favorites->RemoveItem(int32(0)))
            delete item;
        for (auto& f : settings.favorites) {
            std::string shown = "\\\\" + f.host + (f.share.empty() ? "" : "\\" + f.share);
            std::string text = f.name + "  —  " + shown;
            if (!f.user.empty())
                text += "  (" + f.user + ")";
            favorites->AddItem(new BStringItem(text.c_str()));
        }
        UpdateButtons();
    }
    void UpdateButtons()
    {
        bool selected = favorites->CurrentSelection() >= 0;
        removeFavorite->SetEnabled(selected && !busy);
        connect->SetEnabled(selected && !busy);
        find->SetEnabled(!busy);
        findAll->SetEnabled(!busy);
    }
    // The address field as a server or share. Shows why not in the status line
    // and returns false. (No exceptions in this window: on RenkuOS arm64 they
    // are not caught and would close it.)
    bool Address(smb::Location& l)
    {
        std::string error;
        if (!smb::Location::TryParse(address->Text(), l, error)) {
            status->SetText(rsmb::T(error.c_str()));
            return false;
        }
        if (!l.path.empty()) {
            status->SetText(rsmb::T("Enter a server or share, without a subfolder."));
            return false;
        }
        return true;
    }
    void AddFavorite()
    {
        smb::Location l;
        if (!Address(l))
            return;
        rsmb::Favorite f { name->Text(), l.host, l.share, user->Text(), domain->Text() };
        if (f.name.find_first_not_of(" \t") == std::string::npos)
            f.name = l.share.empty() ? l.host : l.share;
        settings = rsmb::Load();
        // The server keeps one login, used by the volume: this one from now on.
        auto it = std::find_if(settings.servers.begin(), settings.servers.end(),
            [&](const rsmb::Server& s) { return s.host == f.host; });
        rsmb::Server r { f.host, f.user, f.domain, f.share };
        r.autoConnect = reconnect->Value() == B_CONTROL_ON;
        if (it == settings.servers.end())
            settings.servers.push_back(r);
        else {
            it->user = r.user;
            it->domain = r.domain;
            it->autoConnect = r.autoConnect;
        }
        if (*password->Text() && rsmb::Password(r, password->Text()) != B_OK) {
            status->SetText(rsmb::T("Could not store the password in Haiku KeyStore."));
            return;
        }
        auto same = std::find_if(settings.favorites.begin(), settings.favorites.end(),
            [&](const rsmb::Favorite& v) { return v.name == f.name; });
        size_t index = same - settings.favorites.begin();
        if (same == settings.favorites.end())
            settings.favorites.push_back(f);
        else
            *same = f;
        if (rsmb::Save(settings)) {
            status->SetText(rsmb::T("Could not save the favorites."));
            return;
        }
        password->SetText("");
        Reload();
        favorites->Select(int32(index));
        status->SetText(rsmb::T("Added to favorites. Double-click it to open it in Tracker."));
    }
    void RemoveFavorite()
    {
        int32 i = favorites->CurrentSelection();
        settings = rsmb::Load();
        if (i < 0 || size_t(i) >= settings.favorites.size())
            return;
        settings.favorites.erase(settings.favorites.begin() + i);
        if (rsmb::Save(settings))
            status->SetText(rsmb::T("Could not save the favorites."));
        Reload();
    }
    void OpenSelected()
    {
        int32 i = favorites->CurrentSelection();
        if (busy || i < 0 || size_t(i) >= settings.favorites.size())
            return;
        if (worker.joinable())
            worker.join();
        rsmb::Favorite f = settings.favorites[i];
        busy = true;
        UpdateButtons();
        BString text;
        text.SetToFormat(rsmb::T("Connecting to %s…"), f.name.c_str());
        status->SetText(text);
        BMessenger target(this);
        worker = std::thread([f, i, target] {
            BMessage done(Done);
            done.AddInt32("favorite", i);
            done.AddString("text", OpenText(OpenFavorite(f), f.name).String());
            target.SendMessage(&done);
        });
    }
    // Find servers: the servers seen before, the saved ones, mDNS, NetBIOS and
    // WS-Discovery; the whole network only when those find nothing. Scan whole
    // network (all): every address of the network as well.
    void FindServers(bool all)
    {
        if (busy)
            return;
        if (worker.joinable())
            worker.join();
        busy = true;
        cancel = false;
        UpdateButtons();
        status->SetText(rsmb::T(all ? "Scanning the whole network…" : "Searching the network…"));
        BMessenger target(this);
        worker = std::thread([this, target, all] {
            std::string text;
            std::vector<smb::Network> nets;
            if (!smb::TryLocalNetworks(nets)) { // subnets of the connected interfaces
                BMessage done(Done);
                done.AddString("text", rsmb::T("Cannot read network interfaces."));
                target.SendMessage(&done);
                return;
            }
            std::vector<std::string> saved;
            for (auto& s : rsmb::Load().servers)
                saved.push_back(s.host);
            size_t found = 0, locked = 0;
            bool saveFailed = false;
            smb::Discover(
                nets, saved, all ? smb::Sweep::Always : smb::Sweep::IfNothing, 0, cancel,
                [&](const std::string& address, const std::string& announced, const char*) {
                    // The name Finder would show.
                    auto host = announced.empty() ? smb::HostName(address) : announced;
                    auto current = rsmb::Load();
                    if (std::none_of(current.servers.begin(), current.servers.end(),
                            [&](const rsmb::Server& r) {
                                return r.host == host || r.host == address || smb::ResolveHost(r.host) == address;
                            })) {
                        current.servers.push_back({ host, "", "", "" });
                        if (rsmb::Save(current))
                            saveFailed = true;
                    }
                    ++found;
                    std::vector<std::string> shares;
                    std::string error;
                    if (smb::ListShares(host, rsmb::Auth(host), shares, error))
                        ++locked;
                },
                [](uint64_t, uint64_t) { });
            text = found ? rsmb::TCount("Found 1 server.", "Found %d servers.", found).String()
                         : rsmb::T("No servers on this network. Enter a server address and save it.");
            if (locked)
                text = text + " "
                    + rsmb::TCount("1 needs a login: select it and enter it.",
                        "%d need a login: select one and enter it.", locked).String();
            if (saveFailed)
                text = rsmb::T("Cannot save discovered server.");
            BMessage done(Done);
            done.AddString("text", text.c_str());
            target.SendMessage(&done);
        });
    }
    void SaveLogin()
    {
        smb::Location l;
        if (!Address(l))
            return;
        rsmb::Server r { l.host, user->Text(), domain->Text(), l.share };
        r.autoConnect = reconnect->Value() == B_CONTROL_ON;
        settings = rsmb::Load();
        auto it = std::find_if(settings.servers.begin(), settings.servers.end(),
            [&](const rsmb::Server& s) { return s.host == r.host; });
        if (it == settings.servers.end())
            settings.servers.push_back(r);
        else
            *it = r;
        if (*password->Text() && rsmb::Password(r, password->Text()) != B_OK) {
            status->SetText(rsmb::T("Could not store the password in Haiku KeyStore."));
            return;
        }
        if (rsmb::Save(settings)) {
            status->SetText(rsmb::T("Could not save the login."));
            return;
        }
        password->SetText("");
        Reload();
        status->SetText(rsmb::T("Saved. Open the server in the R SMB volume on the Desktop."));
    }

public:
    Window()
        : BWindow(BRect(120, 100, 720, 460), rsmb::T("R SMB settings"), B_TITLED_WINDOW,
              B_AUTO_UPDATE_SIZE_LIMITS | B_QUIT_ON_WINDOW_CLOSE)
    {
        servers = new BListView("servers");
        servers->SetSelectionMessage(new BMessage(Select));
        address = new BTextControl("address", rsmb::T("Server:"), "", nullptr);
        address->SetToolTip(rsmb::T("Name or IP address, or smb://server/share"));
        user = new BTextControl("user", rsmb::T("User:"), "", nullptr);
        user->SetToolTip(rsmb::T("Leave blank to connect as guest"));
        password = new BTextControl("password", rsmb::T("Password:"), "", nullptr);
        password->TextView()->HideTyping(true);
        domain = new BTextControl("domain", rsmb::T("Domain:"), "", nullptr);
        reconnect = new BCheckBox("reconnect", rsmb::T("Connect at login and after network changes"), nullptr);
        reconnect->SetValue(B_CONTROL_ON);
        find = new BButton("find", rsmb::T("Find servers"), new BMessage(Scan));
        find->SetToolTip(rsmb::T("Servers found before, and those that announce themselves"));
        findAll = new BButton("find-all", rsmb::T("Scan whole network"), new BMessage(ScanAll));
        findAll->SetToolTip(rsmb::T("Asks every address of this network: slower, and busier on Wi-Fi"));
        save = new BButton("save", rsmb::T("Save login"), new BMessage(Save));
        status = new BStringView("status", rsmb::T("Select a server to enter its login, or add one."));
        BStringView* serversLabel = new BStringView("servers-label", rsmb::T("Servers"));
        serversLabel->SetFont(be_bold_font);
        BStringView* loginLabel = new BStringView("login-label", rsmb::T("Login"));
        loginLabel->SetFont(be_bold_font);
        favorites = new BListView("favorites");
        favorites->SetSelectionMessage(new BMessage(FavoriteSelect));
        favorites->SetInvocationMessage(new BMessage(FavoriteOpen));
        favorites->SetToolTip(rsmb::T("Double-click a favorite to open it in Tracker."));
        BScrollView* favoritesScroll = new BScrollView("favorites-scroll", favorites, 0, false, true);
        font_height fh;
        be_plain_font->GetHeight(&fh);
        favoritesScroll->SetExplicitMinSize(BSize(B_SIZE_UNSET, (fh.ascent + fh.descent + fh.leading + 2) * 4));
        name = new BTextControl("name", rsmb::T("Name:"), "", nullptr);
        addFavorite = new BButton("add-favorite", rsmb::T("Add to favorites"), new BMessage(FavoriteAdd));
        removeFavorite = new BButton("remove-favorite", rsmb::T("Remove"), new BMessage(FavoriteRemove));
        connect = new BButton("connect", rsmb::T("Connect"), new BMessage(FavoriteOpen));
        BStringView* favoritesLabel = new BStringView("favorites-label", rsmb::T("Favorites"));
        favoritesLabel->SetFont(be_bold_font);
        BLayoutBuilder::Group<>(this, B_VERTICAL)
            .SetInsets(B_USE_WINDOW_SPACING)
            .AddGroup(B_HORIZONTAL, B_USE_BIG_SPACING)
                .AddGroup(B_VERTICAL)
                    .Add(serversLabel)
                    .Add(serversScroll = new BScrollView("scroll", servers, 0, false, true), 1)
                    .AddGroup(B_HORIZONTAL)
                        .Add(find)
                        .Add(findAll)
                    .End()
                .End()
                .AddGroup(B_VERTICAL)
                    .Add(loginLabel)
                    .AddGrid()
                        .AddTextControl(address, 0, 0)
                        .AddTextControl(user, 0, 1)
                        .AddTextControl(password, 0, 2)
                        .AddTextControl(domain, 0, 3)
                    .End()
                    .Add(reconnect)
                    .AddGroup(B_HORIZONTAL)
                        .AddGlue()
                        .Add(save)
                    .End()
                    .Add(new BStringView("password-note", rsmb::T("Passwords are kept in Haiku KeyStore.")))
                    .AddGlue()
                .End()
            .End()
            .Add(favoritesLabel)
            .Add(favoritesScroll, 1)
            .AddGroup(B_HORIZONTAL)
                .Add(name->CreateLabelLayoutItem())
                .Add(name->CreateTextViewLayoutItem(), 1)
                .Add(removeFavorite)
                .Add(addFavorite)
                .Add(connect)
            .End()
            .Add(status);
        save->MakeDefault(true);
        Reload();
        CenterOnScreen();
        Show();
    }
    ~Window()
    {
        cancel = true;
        if (worker.joinable())
            worker.join();
    }
    bool QuitRequested() override
    {
        cancel = true;
        return true;
    }
    void MessageReceived(BMessage* m) override
    {
        switch (m->what) {
        case Scan:
            FindServers(false);
            break;
        case ScanAll:
            FindServers(true);
            break;
        case Select: {
            int32 i = servers->CurrentSelection();
            if (i >= 0 && size_t(i) < settings.servers.size()) {
                auto& s = settings.servers[i];
                address->SetText(smb::Location { s.host, s.share, "" }.URL().c_str());
                user->SetText(s.user.c_str());
                domain->SetText(s.domain.c_str());
                reconnect->SetValue(s.autoConnect ? B_CONTROL_ON : B_CONTROL_OFF);
                password->SetText("");
                password->MakeFocus(true);
            }
            break;
        }
        case Save:
            if (!busy)
                SaveLogin();
            break;
        case FavoriteSelect: {
            int32 i = favorites->CurrentSelection();
            if (i >= 0 && size_t(i) < settings.favorites.size()) {
                auto& f = settings.favorites[i];
                name->SetText(f.name.c_str());
                address->SetText(smb::Location { f.host, f.share, "" }.URL().c_str());
                user->SetText(f.user.c_str());
                domain->SetText(f.domain.c_str());
                for (auto& s : settings.servers)
                    if (s.host == f.host)
                        reconnect->SetValue(s.autoConnect ? B_CONTROL_ON : B_CONTROL_OFF);
                password->SetText("");
            }
            UpdateButtons();
            break;
        }
        case FavoriteOpen:
            OpenSelected();
            break;
        case FavoriteAdd:
            if (!busy)
                AddFavorite();
            break;
        case FavoriteRemove:
            if (!busy)
                RemoveFavorite();
            break;
        case Done: {
            busy = false;
            const char* s;
            if (m->FindString("text", &s) == B_OK)
                status->SetText(s);
            Reload();
            int32 favorite;
            if (m->FindInt32("favorite", &favorite) == B_OK)
                favorites->Select(favorite); // its server's login may have changed
            break;
        }
        default:
            BWindow::MessageReceived(m);
        }
    }
};
// RSMB runs as several programs at once - the RSMB --watch login job, the
// volume's --auth helper, RSMB --open, the settings window - so it is not
// single-launch: with B_SINGLE_LAUNCH the system took the running watcher for
// the app, and both the settings window and the volume's password lookup
// quietly handed over to it and quit. One settings window is kept here
// instead: the first one holds a port of this name, and a second start brings
// its window to the front. (Not every team with RSMB's signature: RSMB --open
// has it too, and never reads its messages.)
const char* const kSettingsPort = "R SMB settings";
class Application : public BApplication {
    Window* window = nullptr;
    bool forwarded = false;

public:
    Application()
        : BApplication(rsmb::Signature)
    {
        port_info info;
        if (get_port_info(find_port(kSettingsPort), &info) == B_OK && info.team != Team()) {
            BMessenger other(nullptr, info.team);
            forwarded = other.IsValid() && other.SendMessage(Configure) == B_OK;
        }
        if (!forwarded)
            create_port(1, kSettingsPort);
    }
    void ReadyToRun() override
    {
        if (forwarded)
            PostMessage(B_QUIT_REQUESTED);
        else if (!window)
            window = new Window;
    }
    void MessageReceived(BMessage* m) override
    {
        if (m->what == Configure && forwarded)
            return;
        if (m->what == Configure) {
            if (!window)
                window = new Window;
            window->Activate();
        } else
            BApplication::MessageReceived(m);
    }
};
// The version in RSMB's own resources (resources/App.rdef).
std::string Version()
{
    image_info image;
    int32 cookie = 0;
    while (get_next_image_info(B_CURRENT_TEAM, &cookie, &image) == B_OK) {
        if (image.type != B_APP_IMAGE)
            continue;
        BFile file(image.name, B_READ_ONLY);
        BAppFileInfo info(&file);
        version_info v;
        if (info.InitCheck() == B_OK && info.GetVersionInfo(&v, B_APP_VERSION_KIND) == B_OK)
            return std::to_string(v.major) + "." + std::to_string(v.middle) + "." + std::to_string(v.minor);
        break;
    }
    return "(unknown version)";
}
void Usage(FILE* out)
{
    fputs("Usage: RSMB [option]\n"
          "With no option, opens R SMB settings (or brings them to the front).\n"
          "\n"
          "  --open <name>          open the favorite <name> in Tracker\n"
          "  --find-servers         list the SMB servers on this network: those found\n"
          "                         before, saved, or announced (mDNS, NetBIOS,\n"
          "                         WS-Discovery); every address only if none answer\n"
          "  --scan-network         the same, and ask every address of the network\n"
          "  --add-server <smb://server[/share]>\n"
          "                         add a server to the saved servers\n"
          "  --auto <server> on|off connect that saved server at login and after\n"
          "                         network changes, or not\n"
          "  --enable, --disable    turn R SMB on or off (mounts or unmounts the volume)\n"
          "  --mount, --unmount     mount or unmount the R SMB volume\n"
          "  --is-mounted           exit 0 if the volume is mounted, 1 if not\n"
          "  --restore              mount the volume if R SMB is turned on\n"
          "  --watch                keep saved servers connected (the login job)\n"
          "  --stop-watch           stop a running RSMB --watch\n"
          "  --installed            run by the package after it is installed\n"
          "  --auth <server>        password helper of the volume (internal)\n"
          "  -h, --help             show this help\n"
          "  --version              show the version\n",
        out);
}
}
int main(int argc, char** argv)
{
    if ((argc == 3 || argc == 4) && std::string(argv[1]) == "--auth") {
        // From the volume: the answer goes to the pipe it names (see Settings.h).
        if (argc == 4) {
            int fd = atoi(argv[3]);
            if (fd <= STDERR_FILENO || dup2(fd, STDOUT_FILENO) < 0)
                return 1;
            close(fd);
        }
        BApplication helper("application/x-vnd.R-SMB-auth");
        auto a = rsmb::Auth(argv[2]);
        // libbe may print warnings to stdout first; the volume reads only the "auth" line.
        printf("auth %s %s %s\n", rsmb::Hex(a.user).c_str(), rsmb::Hex(a.password).c_str(),
            rsmb::Hex(a.domain).c_str());
        return 0;
    }
    if (argc >= 2) {
        std::string a = argv[1];
        // Before any BApplication: these never touch a running RSMB.
        if (a == "--help" || a == "-h") {
            Usage(stdout);
            return 0;
        }
        if (a == "--version") {
            printf("R SMB %s\n", Version().c_str());
            return 0;
        }
        if (a == "--is-mounted")
            return Mounted() ? 0 : 1;
        if (a == "--restore")
            return rsmb::Load().enabled ? MountVolume() : 0;
        if (a == "--watch")
            return rsmb::Watch();
        if (a == "--stop-watch") {
            rsmb::StopWatch();
            return 0;
        }
        if (a == "--auto" && argc == 4) {
            // RSMB --auto <server> on|off: reconnect that saved server by itself, or not.
            auto s = rsmb::Load();
            bool found = false;
            for (auto& r : s.servers)
                if (r.host == argv[2]) {
                    r.autoConnect = std::string(argv[3]) != "off";
                    found = true;
                }
            return found ? rsmb::Save(s) : 1;
        }
        if (a == "--mount")
            return MountVolume();
        if (a == "--unmount")
            return StopVolume();
        if (a == "--enable")
            return SetEnabled(true);
        if (a == "--installed") {
            // Package post-install: turn on for a first install, keep the user's choice on upgrade.
            struct stat st { };
            if (stat(rsmb::ConfigPath().c_str(), &st) != 0)
                return SetEnabled(true);
            return rsmb::Load().enabled ? MountVolume() : 0;
        }
        if (a == "--disable")
            return SetEnabled(false);
        if (a == "--open" && argc == 3) {
            // RSMB --open <favorite name>: as a double-click in Favorites.
            rsmb::Favorite f;
            for (auto& v : rsmb::Load().favorites)
                if (v.name == argv[2])
                    f = v;
            if (f.host.empty()) {
                fprintf(stderr, "RSMB: no favorite named %s\n", argv[2]);
                return 1;
            }
            // RSMB's own signature, as in its resources (another one makes libbe
            // complain); the settings window does not take this team for itself.
            BApplication helper(rsmb::Signature);
            int r = OpenFavorite(f);
            if (r != Opened)
                fprintf(stderr, "RSMB: %s\n", OpenText(r, f.name).String());
            return r;
        }
        if ((a == "--find-servers" || a == "--scan-network") && argc == 2) {
            // Prints address, name and how it was found; the volume lists them too.
            std::vector<smb::Network> nets;
            if (!smb::TryLocalNetworks(nets)) {
                fprintf(stderr, "RSMB: cannot read network interfaces\n");
                return 1;
            }
            std::vector<std::string> saved;
            for (auto& s : rsmb::Load().servers)
                saved.push_back(s.host);
            std::atomic<bool> stop(false);
            std::vector<std::pair<std::string, std::string>> found;
            auto report = smb::Discover(nets, saved,
                a == "--scan-network" ? smb::Sweep::Always : smb::Sweep::IfNothing, 0, stop,
                [&](const std::string& address, const std::string&, const char* how) {
                    found.push_back({ address, how });
                },
                [](uint64_t, uint64_t) { });
            for (auto& f : found) {
                auto name = smb::HostName(f.first);
                printf("%s\t%s\t%s\n", f.first.c_str(), name == f.first ? "-" : name.c_str(), f.second.c_str());
            }
            std::string networks;
            for (auto& n : nets)
                networks += (networks.empty() ? "" : " ") + n.label;
            fprintf(stderr, "RSMB: %s: %s\n", networks.empty() ? "no network" : networks.c_str(),
                report.Summary().c_str());
            return found.empty() ? 1 : 0;
        }
        if (a == "--add-server" && argc == 3) {
            smb::Location l;
            std::string error;
            if (!smb::Location::TryParse(argv[2], l, error)) {
                fprintf(stderr, "RSMB: %s\n", error.c_str());
                return 1;
            }
            auto s = rsmb::Load();
            s.servers.push_back({ l.host, "", "", l.share });
            return rsmb::Save(s);
        }
        if (a.size() > 1 && a[0] == '-') {
            // An unknown option, or a known one with the wrong arguments.
            fprintf(stderr, "RSMB: unknown option or missing argument: %s\n", argv[1]);
            Usage(stderr);
            return 2;
        }
    }
    Application app;
    app.Run();
    return 0;
}
