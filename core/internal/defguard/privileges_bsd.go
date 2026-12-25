//go:build darwin || freebsd

package defguard

func DropPrivileges() error { return dropElevatedIDs() }
