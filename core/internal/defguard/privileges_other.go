//go:build !linux && !darwin && !freebsd

package defguard

func DropPrivileges() error { return nil }
