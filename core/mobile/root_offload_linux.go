package mobile

import (
	"errors"
	"net"
	"slices"
	"syscall"
	"unsafe"

	"github.com/sagernet/netlink"
	"github.com/sagernet/netlink/nl"
	E "github.com/sagernet/sing/common/exceptions"
	"golang.org/x/sys/unix"
)

const (
	rootPassPriority = 1
	rootPassHandle   = 0x7468726f
	rootPassName     = "throne_pass"
)

var (
	// r0 = TC_ACT_OK; exit
	rootPassProgram = [...]uint64{0xb7, 0x95}
	rootPassLicense = [...]byte{'G', 'P', 'L', 0}
)

// From Android 12 on, tc programs on a tethered interface forward its IPv6, and the IPv4 connections
// Android has translated, before any routing or netfilter rule sees them. The tether_offload_disabled
// setting only stops the hardware offload. A filter ahead of those programs passes every packet to
// the stack, where the session's rules are.
func (t *RootTun) passTethered(c *rootTunConfig) {
	names := c.tethered()
	for _, name := range names {
		if err := rootAddPass(name); err != nil {
			rootWarnOnce("tethering offload of " + name + " may bypass the core: " + err.Error())
		}
	}
	if t.config == nil {
		return
	}
	for _, name := range t.config.tethered() {
		if slices.Contains(names, name) {
			continue
		}
		if iface, err := net.InterfaceByName(name); err == nil {
			if err = rootDeletePass(iface.Index); err != nil {
				rootWarnf("stop passing %s: %v", name, err)
			}
		}
	}
}

func (c *rootTunConfig) tethered() []string {
	if !c.tether {
		return nil
	}
	return c.tetherInterfaces
}

func rootPassFilter(index int) *netlink.BpfFilter {
	return &netlink.BpfFilter{
		FilterAttrs: netlink.FilterAttrs{
			LinkIndex: index,
			Parent:    netlink.HANDLE_MIN_INGRESS,
			Handle:    rootPassHandle,
			Priority:  rootPassPriority,
			Protocol:  unix.ETH_P_ALL,
		},
		Fd:           -1,
		Name:         rootPassName,
		DirectAction: true,
	}
}

func rootAddPass(name string) error {
	iface, err := net.InterfaceByName(name)
	if err != nil {
		return nil
	}
	err = netlink.QdiscAdd(&netlink.GenericQdisc{
		QdiscAttrs: netlink.QdiscAttrs{
			LinkIndex: iface.Index,
			Handle:    netlink.MakeHandle(0xffff, 0),
			Parent:    netlink.HANDLE_CLSACT,
		},
		QdiscType: "clsact",
	})
	if errors.Is(err, unix.ENODEV) {
		return nil
	}
	if err != nil && !errors.Is(err, unix.EEXIST) {
		return E.Cause(err, "add clsact")
	}
	filter := rootPassFilter(iface.Index)
	if filter.Fd, err = rootLoadPassProgram(); err != nil {
		return E.Cause(err, "load program")
	}
	defer unix.Close(filter.Fd)
	err = netlink.FilterAdd(filter)
	if err != nil && !errors.Is(err, unix.EEXIST) {
		// Android 12 has its own IPv6 program at this priority, later versions start at 2.
		own := &netlink.BpfFilter{FilterAttrs: filter.FilterAttrs}
		own.Handle, own.Protocol = 0, unix.ETH_P_IPV6
		if netlink.FilterDel(own) == nil {
			err = netlink.FilterAdd(filter)
		}
	}
	if err != nil && !errors.Is(err, unix.EEXIST) && !errors.Is(err, unix.ENODEV) {
		return E.Cause(err, "add filter")
	}
	return nil
}

func rootLoadPassProgram() (int, error) {
	attr := struct {
		kind         uint32
		count        uint32
		instructions uint64
		license      uint64
	}{
		kind:         unix.BPF_PROG_TYPE_SCHED_CLS,
		count:        uint32(len(rootPassProgram)),
		instructions: uint64(uintptr(unsafe.Pointer(&rootPassProgram))),
		license:      uint64(uintptr(unsafe.Pointer(&rootPassLicense))),
	}
	load := func() (int, syscall.Errno) {
		fd, _, errno := unix.Syscall(unix.SYS_BPF, unix.BPF_PROG_LOAD, uintptr(unsafe.Pointer(&attr)), unsafe.Sizeof(attr))
		return int(fd), errno
	}
	fd, errno := load()
	if errno == unix.EPERM {
		// Kernels before 5.11 count programs as locked memory of the user, and Android's own already
		// put root over the default limit.
		_ = unix.Setrlimit(unix.RLIMIT_MEMLOCK, &unix.Rlimit{Cur: unix.RLIM_INFINITY, Max: unix.RLIM_INFINITY})
		fd, errno = load()
	}
	if errno != 0 {
		return -1, errno
	}
	return fd, nil
}

func rootDeletePass(index int) error {
	err := netlink.FilterDel(rootPassFilter(index))
	for _, absent := range []error{unix.ENOENT, unix.EINVAL, unix.ENODEV, unix.EOPNOTSUPP} {
		if errors.Is(err, absent) {
			return nil
		}
	}
	return err
}

// Every interface is asked: a helper that died left no list of the ones it had.
func rootDeletePasses() error {
	interfaces, err := net.Interfaces()
	if err != nil {
		return E.Cause(err, "list interfaces")
	}
	var errs []error
	for _, iface := range interfaces {
		if err = rootDeletePass(iface.Index); err != nil {
			errs = append(errs, E.Cause(err, "delete filter of ", iface.Name))
		}
	}
	return E.Errors(errs...)
}

// netd drops the qdisc, and the filter with it, whenever tethering stops, and the interface may be
// back under the same name before any other update.
func (t *RootTun) passChanged(w *rootRuleWatch, indexes []int) {
	rootAccess.Lock()
	defer rootAccess.Unlock()
	if t.stopped || t.watch != w {
		return
	}
	for _, name := range t.config.tethered() {
		if iface, err := net.InterfaceByName(name); err == nil && slices.Contains(indexes, iface.Index) {
			t.passTethered(t.config)
			return
		}
	}
}

// The interfaces whose qdiscs or filters changed.
func rootFilterChanges(data []byte) []int {
	messages, err := syscall.ParseNetlinkMessage(data)
	if err != nil {
		return nil
	}
	var indexes []int
	for _, message := range messages {
		switch message.Header.Type {
		case unix.RTM_NEWQDISC, unix.RTM_DELQDISC, unix.RTM_NEWTFILTER, unix.RTM_DELTFILTER:
			if len(message.Data) >= 8 {
				index := int(int32(nl.NativeEndian().Uint32(message.Data[4:])))
				if !slices.Contains(indexes, index) {
					indexes = append(indexes, index)
				}
			}
		}
	}
	return indexes
}
