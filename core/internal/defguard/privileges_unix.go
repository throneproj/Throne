//go:build linux || darwin || freebsd

package defguard

import (
	"fmt"
	"os"
	"syscall"
)

// The main ThroneCore executable can be setuid. Defguard is only a
// control-plane client, and must not run HTTP requests with elevated IDs.
func dropElevatedIDs() error {
	uid, gid := os.Getuid(), os.Getgid()
	if os.Geteuid() != uid || os.Getegid() != gid {
		if err := syscall.Setgroups([]int{gid}); err != nil {
			return fmt.Errorf("drop supplementary groups: %w", err)
		}
		if err := syscall.Setgid(gid); err != nil {
			return fmt.Errorf("drop group: %w", err)
		}
		if err := syscall.Setuid(uid); err != nil {
			return fmt.Errorf("drop user: %w", err)
		}
	}
	return nil
}
