package rpc

import (
	"sync"
	"sync/atomic"
	"time"

	"ThroneCore/internal/boxmain"

	"github.com/gofrs/uuid/v5"
	"github.com/sagernet/sing-box/common/trafficcontrol"
	"github.com/sagernet/sing/common/observable"
	"github.com/sagernet/sing/service"
)

const (
	// Two of the GUI's relaxed polls.
	closedHistoryWindow = 10 * time.Second
	closedHistoryLimit  = 1000
)

// Seeded from the clock, so a cursor kept from an earlier core process is behind every entry of this one.
var closedSeq atomic.Uint64

func init() {
	closedSeq.Store(uint64(time.Now().UnixNano()))
}

type closedEntry struct {
	seq        uint64
	recordedAt time.Time
	metadata   *trafficcontrol.TrackerMetadata
}

// closedHistory keeps a box's recently closed connections apart from the traffic manager's ring, which every GC cycle clears.
type closedHistory struct {
	manager      *trafficcontrol.Manager
	subscription observable.Subscription[trafficcontrol.ConnectionEvent]
	access       sync.Mutex
	entries      []closedEntry
	ids          map[uuid.UUID]struct{}
}

func watchClosed(box *boxmain.Box) *closedHistory {
	manager := service.PtrFromContext[trafficcontrol.Manager](box.Context())
	if manager == nil {
		return nil
	}
	subscription, done, err := manager.SubscribeEvents()
	if err != nil {
		return nil
	}
	history := &closedHistory{
		manager:      manager,
		subscription: subscription,
		ids:          make(map[uuid.UUID]struct{}),
	}
	history.resync()
	go history.drain(done)
	return history
}

func (h *closedHistory) close() {
	if h != nil {
		h.manager.UnSubscribeEvents(h.subscription)
	}
}

// The observer drops events for a listener whose buffer is full, so a buffer seen full is made up from the manager's ring once drained.
func (h *closedHistory) drain(done <-chan struct{}) {
	var overflowed bool
	for {
		select {
		case <-done:
			return
		case event := <-h.subscription:
			overflowed = overflowed || len(h.subscription) >= cap(h.subscription)-1
			if event.Type == trafficcontrol.ConnectionEventClosed {
				h.access.Lock()
				h.add(event.Metadata, time.Now())
				h.access.Unlock()
			}
			if overflowed && len(h.subscription) == 0 {
				overflowed = false
				h.resync()
			}
		}
	}
}

func (h *closedHistory) resync() {
	connections := h.manager.ClosedConnections()
	now := time.Now()
	h.access.Lock()
	defer h.access.Unlock()
	for _, metadata := range connections {
		// A pruned entry closed longer ago than the window, so it never comes back as a new one.
		if now.Sub(metadata.ClosedAt) < closedHistoryWindow {
			h.add(metadata, now)
		}
	}
}

// after returns the connections recorded after cursor, oldest first, and the cursor to pass next time.
func (h *closedHistory) after(cursor uint64) ([]*trafficcontrol.TrackerMetadata, uint64) {
	h.access.Lock()
	defer h.access.Unlock()
	h.prune(time.Now())
	latest := closedSeq.Load()
	if cursor > latest {
		cursor = 0
	}
	start := len(h.entries)
	for start > 0 && h.entries[start-1].seq > cursor {
		start--
	}
	connections := make([]*trafficcontrol.TrackerMetadata, 0, len(h.entries)-start)
	for _, entry := range h.entries[start:] {
		connections = append(connections, entry.metadata)
	}
	return connections, latest
}

func (h *closedHistory) add(metadata *trafficcontrol.TrackerMetadata, now time.Time) {
	if _, loaded := h.ids[metadata.ID]; loaded {
		return
	}
	h.prune(now)
	if len(h.entries) >= closedHistoryLimit {
		h.drop(len(h.entries) - closedHistoryLimit + 1)
	}
	h.ids[metadata.ID] = struct{}{}
	h.entries = append(h.entries, closedEntry{seq: closedSeq.Add(1), recordedAt: now, metadata: metadata})
}

func (h *closedHistory) prune(now time.Time) {
	expired := 0
	for expired < len(h.entries) && now.Sub(h.entries[expired].recordedAt) >= closedHistoryWindow {
		expired++
	}
	h.drop(expired)
}

func (h *closedHistory) drop(count int) {
	for _, entry := range h.entries[:count] {
		delete(h.ids, entry.metadata.ID)
	}
	clear(h.entries[:count])
	h.entries = h.entries[count:]
}
