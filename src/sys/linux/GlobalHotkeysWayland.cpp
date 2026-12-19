#include "include/sys/GlobalHotkeyBackend.hpp"

#include <QDebug>
#include <QHash>
#include <QSocketNotifier>

#include <wayland-client.h>
#include <X11/keysym.h>

#include <poll.h>

#include <memory>
#include <string_view>

namespace {
    // Hand-written tables and requests: wayland-scanner's code calls wl_proxy_marshal_flags (libwayland 1.20), which
    // would keep Throne from starting on Debian 10 and Ubuntu 20.04, X11 sessions included.
    const wl_interface *kNoTypes[] = {nullptr, nullptr};
    const wl_interface *kSeatTypes[] = {&wl_seat_interface};
    const wl_interface *kSerialTypes[] = {nullptr, &wl_seat_interface};
    const wl_interface *kSurfaceTypes[] = {&wl_surface_interface};
    const wl_interface *kActivateTypes[] = {nullptr, &wl_surface_interface};

    // wayland-protocols experimental/xx-hotkey/xx-hotkey-v1.xml
    const wl_message kHotkeyRequests[] = {
        {"destroy", "", kNoTypes},
        {"set_description", "s", kNoTypes},
        {"set_seat", "?o", kSeatTypes},
        {"set_key_trigger", "uu", kNoTypes},
        {"set_button_trigger", "uu", kNoTypes},
        {"commit", "", kNoTypes},
    };
    const wl_message kHotkeyEvents[] = {
        {"bound", "", kNoTypes},
        {"denied", "us", kNoTypes},
        {"revoked", "s", kNoTypes},
        {"triggered", "uu", kNoTypes},
        {"released", "uu", kNoTypes},
    };
    const wl_interface kHotkeyInterface = {"xx_hotkey_v1", 1, 6, kHotkeyRequests, 5, kHotkeyEvents};
    const wl_interface *kNewHotkeyTypes[] = {&kHotkeyInterface};
    const wl_message kHotkeyManagerRequests[] = {
        {"destroy", "", kNoTypes},
        {"set_app_id", "s", kNoTypes},
        {"create_hotkey", "n", kNewHotkeyTypes},
    };
    const wl_interface kHotkeyManagerInterface = {"xx_hotkey_manager_v1", 1, 3, kHotkeyManagerRequests, 0, nullptr};

    // wayland-protocols staging/xdg-activation/xdg-activation-v1.xml
    const wl_message kTokenRequests[] = {
        {"set_serial", "uo", kSerialTypes},
        {"set_app_id", "s", kNoTypes},
        {"set_surface", "o", kSurfaceTypes},
        {"commit", "", kNoTypes},
        {"destroy", "", kNoTypes},
    };
    const wl_message kTokenEvents[] = {{"done", "s", kNoTypes}};
    const wl_interface kTokenInterface = {"xdg_activation_token_v1", 1, 5, kTokenRequests, 1, kTokenEvents};
    const wl_interface *kNewTokenTypes[] = {&kTokenInterface};
    const wl_message kActivationRequests[] = {
        {"destroy", "", kNoTypes},
        {"get_activation_token", "n", kNewTokenTypes},
        {"activate", "so", kActivateTypes},
    };
    const wl_interface kActivationInterface = {"xdg_activation_v1", 1, 3, kActivationRequests, 0, nullptr};

    enum : uint32_t { HotkeyDestroy = 0, HotkeySetDescription = 1, HotkeySetKeyTrigger = 3, HotkeyCommit = 5 };
    enum : uint32_t { HotkeyManagerDestroy = 0, HotkeyManagerCreateHotkey = 2 };
    enum : uint32_t { TokenSetSerial = 0, TokenCommit = 3, TokenDestroy = 4 };
    enum : uint32_t { ActivationDestroy = 0, ActivationGetToken = 1 };
    constexpr uint32_t kDeniedAlreadyBound = 0;

    struct RegistryListener {
        void (*global)(void *data, wl_proxy *registry, uint32_t name, const char *interface, uint32_t version);
        void (*globalRemove)(void *data, wl_proxy *registry, uint32_t name);
    };

    struct HotkeyListener {
        void (*bound)(void *data, wl_proxy *hotkey);
        void (*denied)(void *data, wl_proxy *hotkey, uint32_t reason, const char *message);
        void (*revoked)(void *data, wl_proxy *hotkey, const char *message);
        void (*triggered)(void *data, wl_proxy *hotkey, uint32_t serial, uint32_t time);
        void (*released)(void *data, wl_proxy *hotkey, uint32_t serial, uint32_t time);
    };

    struct TokenListener {
        void (*done)(void *data, wl_proxy *token, const char *value);
    };

    void addListener(wl_proxy *proxy, const void *listener, void *data) {
        wl_proxy_add_listener(proxy, reinterpret_cast<void (**)(void)>(const_cast<void *>(listener)), data);
    }

    void destroyProxy(wl_proxy *proxy, uint32_t destructor) {
        wl_proxy_marshal(proxy, destructor);
        wl_proxy_destroy(proxy);
    }

    uint32_t hotkeyModifiers(Qt::KeyboardModifiers modifiers) {
        uint32_t result = 0;
        if (modifiers.testFlag(Qt::ShiftModifier)) result |= 1;
        if (modifiers.testFlag(Qt::ControlModifier)) result |= 2;
        if (modifiers.testFlag(Qt::AltModifier)) result |= 4;
        if (modifiers.testFlag(Qt::MetaModifier)) result |= 8;
        return result;
    }

    QString deniedError(uint32_t reason, const char *message) {
        if (reason == kDeniedAlreadyBound) return GlobalHotkeyBackend_Taken();
        const QString detail = QString::fromUtf8(message).trimmed();
        if (detail.isEmpty()) return QCoreApplication::translate("GlobalHotkeys", "The desktop doesn't allow this key.");
        return QCoreApplication::translate("GlobalHotkeys", "The desktop doesn't allow this key: %1").arg(detail);
    }

    QString connectionLost() {
        return QCoreApplication::translate("GlobalHotkeys", "The connection to the Wayland compositor was lost.");
    }

    class WaylandBackend final : public GlobalHotkeyBackend {
    public:
        WaylandBackend() : display(wl_display_connect(nullptr)) {
            if (!display) return;
            registry = wl_proxy_marshal_constructor(reinterpret_cast<wl_proxy *>(display), WL_DISPLAY_GET_REGISTRY, &wl_registry_interface, nullptr);
            if (!registry) return;
            addListener(registry, &registryListener, this);
            if (wl_display_roundtrip(display) < 0 || !manager) return;
            notifier = std::make_unique<QSocketNotifier>(wl_display_get_fd(display), QSocketNotifier::Read);
            QObject::connect(notifier.get(), &QSocketNotifier::activated, notifier.get(), [this] { dispatch(); });
        }

        ~WaylandBackend() override {
            notifier.reset();
            if (!display) return;
            for (auto it = tokens.cbegin(); it != tokens.cend(); ++it) destroyProxy(it.key(), TokenDestroy);
            for (const auto &hotkey : std::as_const(hotkeys)) {
                if (hotkey.proxy) destroyProxy(hotkey.proxy, HotkeyDestroy);
            }
            if (manager) destroyProxy(manager, HotkeyManagerDestroy);
            if (activation) destroyProxy(activation, ActivationDestroy);
            if (seat) wl_proxy_destroy(seat);
            if (registry) wl_proxy_destroy(registry);
            wl_display_flush(display);
            wl_display_disconnect(display);
        }

        bool ready() const {
            return notifier != nullptr;
        }

        QString add(int slot, const QString &, const QString &text, QKeyCombination key) override {
            if (!connected()) return connectionLost();
            // The compositor matches the unshifted keysym, and Qt reports Shift+Tab as Backtab.
            const uint32_t keysym = key.key() == Qt::Key_Backtab ? XK_Tab : GlobalHotkeyBackend_Keysyms(key).value(0);
            if (!keysym) return GlobalHotkeyBackend_Unmappable();

            auto *proxy = wl_proxy_marshal_constructor(manager, HotkeyManagerCreateHotkey, &kHotkeyInterface, nullptr);
            if (!proxy) return connectionLost();
            addListener(proxy, &hotkeyListener, this);
            wl_proxy_marshal(proxy, HotkeySetDescription, text.toUtf8().constData());
            wl_proxy_marshal(proxy, HotkeySetKeyTrigger, keysym, hotkeyModifiers(key.keyboardModifiers()));
            wl_proxy_marshal(proxy, HotkeyCommit);
            hotkeys.insert(slot, {proxy, Hotkey::Pending, {}});

            // The protocol orders a commit's answer only against other commits, not against the sync of a round trip.
            awaitedSlot = slot;
            for (int i = 0; i < 5 && hotkeys.value(slot).state == Hotkey::Pending; ++i) {
                if (wl_display_roundtrip(display) < 0) break;
            }
            awaitedSlot = -1;

            const Hotkey hotkey = hotkeys.value(slot);
            if (hotkey.state == Hotkey::Denied || !connected()) {
                remove(slot);
                return hotkey.state == Hotkey::Denied ? hotkey.error : connectionLost();
            }
            flush();
            return {};
        }

        void remove(int slot) override {
            const Hotkey hotkey = hotkeys.take(slot);
            if (hotkey.proxy) destroyProxy(hotkey.proxy, HotkeyDestroy);
            // A token still on its way would fire whatever action this slot holds next.
            for (auto it = tokens.begin(); it != tokens.end();) {
                if (it.value() != slot) {
                    ++it;
                    continue;
                }
                destroyProxy(it.key(), TokenDestroy);
                it = tokens.erase(it);
            }
            flush();
        }

    private:
        struct Hotkey {
            enum State { Pending, Bound, Denied, Revoked };

            wl_proxy *proxy = nullptr;
            State state = Pending;
            QString error;
        };

        static const RegistryListener registryListener;
        static const HotkeyListener hotkeyListener;
        static const TokenListener tokenListener;

        bool connected() const {
            return display && !wl_display_get_error(display);
        }

        void flush() {
            wl_display_flush(display);
            if (connected() || !notifier || !notifier->isEnabled()) return;
            qWarning() << "Global hotkeys stopped: the Wayland connection failed with error" << wl_display_get_error(display);
            notifier->setEnabled(false);
        }

        void dispatch() {
            if (wl_display_prepare_read(display) == 0) {
                // A round trip in add() may have taken the data since the notification, and reading would then block.
                pollfd fd{wl_display_get_fd(display), POLLIN, 0};
                if (::poll(&fd, 1, 0) > 0) {
                    wl_display_read_events(display);
                } else {
                    wl_display_cancel_read(display);
                }
            }
            wl_display_dispatch_pending(display);
            flush();
        }

        wl_proxy *bind(uint32_t name, const wl_interface *interface) {
            return wl_proxy_marshal_constructor_versioned(registry, WL_REGISTRY_BIND, interface, 1, name, interface->name, 1u, nullptr);
        }

        void onGlobal(uint32_t name, std::string_view interface) {
            if (interface == kHotkeyManagerInterface.name && !manager) {
                manager = bind(name, &kHotkeyManagerInterface);
            } else if (interface == kActivationInterface.name && !activation) {
                activation = bind(name, &kActivationInterface);
            } else if (interface == wl_seat_interface.name && !seat) {
                seat = bind(name, &wl_seat_interface);
            }
        }

        int slotOf(const wl_proxy *proxy) const {
            for (auto it = hotkeys.cbegin(); it != hotkeys.cend(); ++it) {
                if (it->proxy == proxy) return it.key();
            }
            return -1;
        }

        void onAnswer(wl_proxy *proxy, Hotkey::State state, const QString &error) {
            const int slot = slotOf(proxy);
            if (slot < 0) return;
            if (state == Hotkey::Denied && slot != awaitedSlot) qWarning() << "Global hotkey refused after registration:" << error;
            auto &hotkey = hotkeys[slot];
            hotkey.state = state;
            hotkey.error = error;
        }

        void onRevoked(wl_proxy *proxy, const char *message) {
            const int slot = slotOf(proxy);
            if (slot < 0) return;
            qWarning() << "Global hotkey withdrawn by the compositor:" << message;
            auto &hotkey = hotkeys[slot];
            destroyProxy(hotkey.proxy, HotkeyDestroy);
            hotkey.proxy = nullptr;
            hotkey.state = Hotkey::Revoked;
        }

        void onTriggered(wl_proxy *proxy, uint32_t serial) {
            const int slot = slotOf(proxy);
            if (slot < 0 || !activated) return;
            wl_proxy *token = activation && seat ? wl_proxy_marshal_constructor(activation, ActivationGetToken, &kTokenInterface, nullptr) : nullptr;
            if (!token) {
                activated(slot);
                return;
            }
            // The hotkey's serial lets the window its action shows take focus.
            addListener(token, &tokenListener, this);
            wl_proxy_marshal(token, TokenSetSerial, serial, seat);
            wl_proxy_marshal(token, TokenCommit);
            tokens.insert(token, slot);
        }

        void onTokenDone(wl_proxy *token, const char *value) {
            const auto it = tokens.constFind(token);
            if (it == tokens.cend()) return;
            const int slot = it.value();
            tokens.erase(it);
            destroyProxy(token, TokenDestroy);
            // Qt's xdg-shell activates with it on the next show() or activateWindow() and unsets it. Not every action
            // raises a window, so the queued unset, which runs after the queued action, keeps it from lingering.
            qputenv("XDG_ACTIVATION_TOKEN", value);
            if (activated) activated(slot);
            QMetaObject::invokeMethod(QCoreApplication::instance(), [] { qunsetenv("XDG_ACTIVATION_TOKEN"); }, Qt::QueuedConnection);
        }

        wl_display *display = nullptr;
        wl_proxy *registry = nullptr;
        wl_proxy *manager = nullptr;
        wl_proxy *activation = nullptr;
        wl_proxy *seat = nullptr;
        std::unique_ptr<QSocketNotifier> notifier;
        QHash<int, Hotkey> hotkeys;
        QHash<wl_proxy *, int> tokens;
        int awaitedSlot = -1;
    };

    const RegistryListener WaylandBackend::registryListener = {
        [](void *data, wl_proxy *, uint32_t name, const char *interface, uint32_t) { static_cast<WaylandBackend *>(data)->onGlobal(name, interface); },
        [](void *, wl_proxy *, uint32_t) {},
    };

    const HotkeyListener WaylandBackend::hotkeyListener = {
        [](void *data, wl_proxy *hotkey) { static_cast<WaylandBackend *>(data)->onAnswer(hotkey, Hotkey::Bound, {}); },
        [](void *data, wl_proxy *hotkey, uint32_t reason, const char *message) {
            static_cast<WaylandBackend *>(data)->onAnswer(hotkey, Hotkey::Denied, deniedError(reason, message));
        },
        [](void *data, wl_proxy *hotkey, const char *message) { static_cast<WaylandBackend *>(data)->onRevoked(hotkey, message); },
        [](void *data, wl_proxy *hotkey, uint32_t serial, uint32_t) { static_cast<WaylandBackend *>(data)->onTriggered(hotkey, serial); },
        [](void *, wl_proxy *, uint32_t, uint32_t) {},
    };

    const TokenListener WaylandBackend::tokenListener = {
        [](void *data, wl_proxy *token, const char *value) { static_cast<WaylandBackend *>(data)->onTokenDone(token, value); },
    };
}

std::unique_ptr<GlobalHotkeyBackend> GlobalHotkeyBackend_CreateWayland() {
    auto backend = std::make_unique<WaylandBackend>();
    if (!backend->ready()) return nullptr;
    return backend;
}
