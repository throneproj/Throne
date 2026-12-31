package mobile

import (
	"errors"
	stdlog "log"
	"os"
	"slices"
	"sync"
	"syscall"
	"time"

	"github.com/sagernet/netlink"
	"github.com/sagernet/netlink/nl"
	"golang.org/x/sys/unix"
)

const (
	rootWatchDebounce = time.Second
	rootWatchFollowUp = 5 * time.Second
)

// A restarting netd flushes every rule but priority 0 and rewrites its parent chains. Deletions are
// watched rather than polled, and verified before anything is restored, since the diffed applies
// delete rules too. After a restore one more pass re-asserts the iptables jumps.
type rootRuleWatch struct {
	file     *os.File
	access   sync.Mutex
	timer    *time.Timer
	closed   bool
	followUp bool
}

func (t *RootTun) startWatchLocked() {
	fd, err := unix.Socket(unix.AF_NETLINK, unix.SOCK_RAW|unix.SOCK_CLOEXEC|unix.SOCK_NONBLOCK, unix.NETLINK_ROUTE)
	if err != nil {
		rootWarnf("watch routing rules: %v", err)
		return
	}
	address := &unix.SockaddrNetlink{Family: unix.AF_NETLINK, Groups: unix.RTMGRP_IPV4_RULE | 1<<(unix.RTNLGRP_IPV6_RULE-1) | 1<<(unix.RTNLGRP_TC-1)}
	if err = unix.Bind(fd, address); err != nil {
		unix.Close(fd)
		rootWarnf("watch routing rules: %v", err)
		return
	}
	if unix.SetsockoptInt(fd, unix.SOL_SOCKET, unix.SO_RCVBUFFORCE, 1<<20) != nil {
		_ = unix.SetsockoptInt(fd, unix.SOL_SOCKET, unix.SO_RCVBUF, 1<<20)
	}
	w := &rootRuleWatch{file: os.NewFile(uintptr(fd), "rule-watch")}
	t.watch = w
	go w.loop(t)
}

func (w *rootRuleWatch) close() {
	w.access.Lock()
	w.closed = true
	if w.timer != nil {
		w.timer.Stop()
	}
	w.access.Unlock()
	w.file.Close()
}

func (w *rootRuleWatch) isClosed() bool {
	w.access.Lock()
	defer w.access.Unlock()
	return w.closed
}

func (w *rootRuleWatch) loop(t *RootTun) {
	buffer := make([]byte, 1<<16)
	for {
		n, err := w.file.Read(buffer)
		switch {
		case err == nil:
			if rootBandRuleDeleted(buffer[:n]) {
				w.schedule(t, rootWatchDebounce, false)
			}
			if indexes := rootFilterChanges(buffer[:n]); len(indexes) > 0 {
				t.passChanged(w, indexes)
			}
		case errors.Is(err, unix.ENOBUFS):
			w.schedule(t, rootWatchDebounce, false)
		default:
			if !w.isClosed() {
				stdlog.Println("root: rule watch stopped:", err)
			}
			return
		}
	}
}

func rootBandRuleDeleted(data []byte) bool {
	messages, err := syscall.ParseNetlinkMessage(data)
	if err != nil {
		return true
	}
	for _, message := range messages {
		if message.Header.Type != unix.RTM_DELRULE {
			continue
		}
		if len(message.Data) < unix.SizeofRtMsg {
			return true
		}
		attrs, err := nl.ParseRouteAttr(message.Data[unix.SizeofRtMsg:])
		if err != nil {
			return true
		}
		priority := 0
		for _, attr := range attrs {
			if attr.Attr.Type == nl.FRA_PRIORITY && len(attr.Value) >= 4 {
				priority = int(nl.NativeEndian().Uint32(attr.Value))
			}
		}
		if priority >= rootRulePriority && priority <= rootRuleNop {
			return true
		}
	}
	return false
}

func (w *rootRuleWatch) schedule(t *RootTun, delay time.Duration, followUp bool) {
	w.access.Lock()
	defer w.access.Unlock()
	if w.closed {
		return
	}
	w.followUp = w.followUp || followUp
	if w.timer == nil {
		w.timer = time.AfterFunc(delay, func() { w.fire(t) })
	} else {
		w.timer.Reset(delay)
	}
}

func (w *rootRuleWatch) fire(t *RootTun) {
	w.access.Lock()
	followUp := w.followUp
	w.followUp = false
	closed := w.closed
	w.access.Unlock()
	if closed {
		return
	}
	rootAccess.Lock()
	restored := false
	if !t.stopped && rootActive == t && t.watch == w {
		restored = t.restoreLocked(followUp)
	}
	rootAccess.Unlock()
	if restored {
		w.schedule(t, rootWatchFollowUp, true)
	}
}

func (t *RootTun) restoreLocked(force bool) bool {
	t.passTethered(t.config)
	missing := false
	for _, family := range rootFamilies {
		listed, err := netlink.RuleList(family)
		if err != nil {
			continue
		}
		if t.nop[family] && !slices.ContainsFunc(listed, func(rule netlink.Rule) bool { return rule.Priority == rootRuleNop }) {
			t.nop[family] = false
			missing = true
		}
		for key, rule := range t.rules {
			if rule.family == family && !slices.ContainsFunc(listed, rule.matches) {
				delete(t.rules, key)
				missing = true
			}
		}
	}
	if !missing && !force {
		return false
	}
	for _, chains := range t.chains {
		chains.forgetJumps()
	}
	if err := t.applyLocked(t.config); err != nil {
		rootWarnf("restore rules: %v", err)
	}
	if missing {
		t.repairs++
		stdlog.Printf("root: restored routing rules removed from outside (%d)", t.repairs)
	}
	return missing
}
