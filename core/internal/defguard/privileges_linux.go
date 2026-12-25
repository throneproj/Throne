package defguard

import (
	"fmt"
	"os"
	"strings"
	"syscall"
	"unsafe"
)

// A file-capability installation can grant CAP_NET_ADMIN without changing
// effective uid. Clear all capabilities from all Go threads before HTTP.
// If the runtime cannot do that (e.g. a cgo build), fail rather than use
// a privileged HTTP client for Defguard.
func DropPrivileges() error {
	if err := dropElevatedIDs(); err != nil {
		return err
	}
	elevated, err := hasCaps()
	if err != nil {
		return err
	}
	if !elevated {
		return nil
	}
	header := struct {
		Version uint32
		PID     int32
	}{0x20080522, 0}
	caps := [2]struct{ Effective, Permitted, Inheritable uint32 }{}
	_, _, errno := syscall.AllThreadsSyscall(syscall.SYS_CAPSET, uintptr(unsafe.Pointer(&header)), uintptr(unsafe.Pointer(&caps)), 0)
	if errno != 0 {
		return fmt.Errorf("drop capabilities: %w", errno)
	}
	if elevated, err = hasCaps(); err != nil || elevated {
		return fmt.Errorf("could not confirm unprivileged Defguard helper")
	}
	return nil
}

func hasCaps() (bool, error) {
	status, err := os.ReadFile("/proc/self/status")
	if err != nil {
		return false, err
	}
	checks := 0
	for _, line := range strings.Split(string(status), "\n") {
		if strings.HasPrefix(line, "CapEff:") || strings.HasPrefix(line, "CapPrm:") || strings.HasPrefix(line, "CapInh:") {
			checks++
			val := strings.TrimSpace(strings.SplitN(line, ":", 2)[1])
			if strings.Trim(val, "0") != "" {
				return true, nil
			}
		}
	}
	if checks != 3 {
		return false, fmt.Errorf("unable to verify capabilities")
	}
	return false, nil
}
