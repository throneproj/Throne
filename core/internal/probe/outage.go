package probe

import (
	"sync"
	"time"

	tun "github.com/sagernet/sing-tun"
	"github.com/sagernet/sing/common/control"
)

// The monitor reports a lost interface only after the route change lands, which a probe's own dial error can beat.
const outageLead = time.Second

type outageWindow struct {
	from, to time.Time
}

// Outage records when the default interface was gone or replaced by another one while URL tests ran.
type Outage struct {
	mu      sync.Mutex
	current *control.Interface
	downAt  time.Time
	windows []outageWindow
}

// WatchOutage follows monitor until stop; a nil monitor records nothing, so every failure stands.
func WatchOutage(monitor tun.DefaultInterfaceMonitor) (*Outage, func()) {
	outage := &Outage{}
	if monitor == nil {
		return outage, func() {}
	}
	element := monitor.RegisterCallback(func(ifc *control.Interface, _ int) {
		outage.update(ifc, time.Now())
	})
	outage.update(monitor.DefaultInterface(), time.Now())
	return outage, func() { monitor.UnregisterCallback(element) }
}

func (o *Outage) update(ifc *control.Interface, at time.Time) {
	o.mu.Lock()
	defer o.mu.Unlock()
	switch {
	case ifc == nil:
		if o.downAt.IsZero() {
			o.downAt = at
		}
	case !o.downAt.IsZero():
		o.windows = append(o.windows, outageWindow{o.downAt, at})
		o.downAt = time.Time{}
	case o.current != nil && (o.current.Index != ifc.Index || o.current.Name != ifc.Name):
		o.windows = append(o.windows, outageWindow{at, at})
	}
	o.current = ifc
}

// Overlaps reports whether a probe running from started to finished saw the interface gone or replaced.
func (o *Outage) Overlaps(started, finished time.Time) bool {
	o.mu.Lock()
	defer o.mu.Unlock()
	if !o.downAt.IsZero() && !finished.Before(o.downAt.Add(-outageLead)) {
		return true
	}
	for _, window := range o.windows {
		if !finished.Before(window.from.Add(-outageLead)) && !started.After(window.to) {
			return true
		}
	}
	return false
}
