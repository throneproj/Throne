// ThroneDefguard is a separate, unprivileged control-plane helper. It never
// runs inside the possibly elevated ThroneCore process.
package main

import (
	"ThroneCore/internal/defguard"
	"context"
	"os"
)

func main() {
	if err := defguard.DropPrivileges(); err != nil {
		os.Exit(1)
	}
	if err := defguard.ServeOne(context.Background(), os.Stdin, os.Stdout); err != nil {
		os.Exit(1)
	}
}
