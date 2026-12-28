package mobile

import (
	"time"

	"ThroneCore/internal/autoselect"

	"github.com/sagernet/sing-box/protocol/group"
)

// The same flattening and action semantics as the desktop's QueryAutoSelectors / AutoSelectorAction RPC
// (internal/rpc/autoselector.go); times are unix milliseconds, 0 = never.

type AutoSelectorMember struct {
	Tag             string
	Rank            int32
	State           string
	Selected        bool
	SelectedUDP     bool
	Qualified       bool
	Active          bool
	AverageMs       int32
	DeviationMs     int32
	MinMs           int32
	MaxMs           int32
	Samples         int32
	Failures        int32
	Probes          int32
	DialTotal       int32
	DialFail        int32
	LastOkMs        int64
	LastProbeMs     int64
	CooldownUntilMs int64
	LastError       string
	Priority        int32
	Streak          int32
	LastFailureMs   int64
	FirstByteMs     int32
	PassiveAnswered int32
	PassiveFailed   int32
	RecentAnswered  int32
	RecentFailed    int32
	SuspectUntilMs  int64
}

type AutoSelectorMemberIterator interface {
	Len() int32
	HasNext() bool
	Next() *AutoSelectorMember
}

type AutoSelectorStatus struct {
	Tag              string
	Phase            string
	Selected         string
	SelectedUDP      string
	Pinned           string
	Strategy         string
	FailbackChecks   int32
	FailbackDelayMs  int64
	Passive          bool
	SitesRemembered  int32
	Balance          bool
	BalanceMode      string
	Suspended        bool
	SuspendedSinceMs int64
	MembersTotal     int32
	MembersProbed    int32
	MembersAlive     int32
	MembersQualified int32
	MembersCooldown  int32
	ProbesInFlight   int32
	RoundsCompleted  int32
	LastRoundMs      int64
	NextRoundMs      int64
	LastSwitchMs     int64
	LastSwitchReason string
	members          []*AutoSelectorMember
}

// Members in rank order.
func (s *AutoSelectorStatus) Members() AutoSelectorMemberIterator {
	return newIterator(s.members)
}

type AutoSelectorStatusIterator interface {
	Len() int32
	HasNext() bool
	Next() *AutoSelectorStatus
}

// Idempotent: reading clears nothing, so any number of pollers may call it. Empty when none runs.
func (i *Instance) QueryAutoSelectors() AutoSelectorStatusIterator {
	var statuses []*AutoSelectorStatus
	for _, selector := range i.autoSelectors() {
		statuses = append(statuses, newAutoSelectorStatus(selector.Status()))
	}
	return newIterator(statuses)
}

// action "recheck" re-probes every member now; "select" pins member, and an empty member hands the group back to
// automatic selection. An empty tag applies the action to every running auto-selector.
func (i *Instance) AutoSelectorAction(tag string, action string, member string) error {
	return autoselect.Act(i.autoSelectors(), tag, action, member)
}

// SetScreenOff tells every auto-selector in the process whether the screen is off: while it is, they probe less
// often, though urgent rounds still run at once. Not tied to an instance, so it holds across restarts.
func SetScreenOff(off bool) {
	group.SetScreenOff(off)
}

func (i *Instance) autoSelectors() []group.AutoSelectorGroup {
	if !i.running() {
		return nil
	}
	return autoselect.Of(i.outbounds)
}

func unixMilliOrZero(t time.Time) int64 {
	if t.IsZero() {
		return 0
	}
	return t.UnixMilli()
}

func newAutoSelectorStatus(status group.AutoSelectorStatus) *AutoSelectorStatus {
	out := &AutoSelectorStatus{
		Tag:              status.Tag,
		Phase:            status.Phase,
		Selected:         status.Selected,
		SelectedUDP:      status.SelectedUDP,
		Pinned:           status.Pinned,
		Strategy:         status.Strategy,
		FailbackChecks:   int32(status.FailbackChecks),
		FailbackDelayMs:  status.FailbackDelay.Milliseconds(),
		Passive:          status.Passive,
		SitesRemembered:  int32(status.SitesRemembered),
		Balance:          status.Balance,
		BalanceMode:      status.BalanceMode,
		Suspended:        status.Suspended,
		SuspendedSinceMs: unixMilliOrZero(status.SuspendedSince),
		MembersTotal:     int32(status.MembersTotal),
		MembersProbed:    int32(status.MembersProbed),
		MembersAlive:     int32(status.MembersAlive),
		MembersQualified: int32(status.MembersQualified),
		MembersCooldown:  int32(status.MembersCooldown),
		ProbesInFlight:   int32(status.ProbesInFlight),
		RoundsCompleted:  int32(status.RoundsCompleted),
		LastRoundMs:      unixMilliOrZero(status.LastRoundAt),
		NextRoundMs:      unixMilliOrZero(status.NextRoundAt),
		LastSwitchMs:     unixMilliOrZero(status.LastSwitchAt),
		LastSwitchReason: status.LastSwitchReason,
		members:          make([]*AutoSelectorMember, 0, len(status.Members)),
	}
	for _, member := range status.Members {
		out.members = append(out.members, &AutoSelectorMember{
			Tag:             member.Tag,
			Rank:            int32(member.Rank),
			State:           member.State,
			Selected:        member.Selected,
			SelectedUDP:     member.SelectedUDP,
			Qualified:       member.Qualified,
			Active:          member.Active,
			AverageMs:       int32(member.AverageMs),
			DeviationMs:     int32(member.DeviationMs),
			MinMs:           int32(member.MinMs),
			MaxMs:           int32(member.MaxMs),
			Samples:         int32(member.Samples),
			Failures:        int32(member.Failures),
			Probes:          int32(member.Probes),
			DialTotal:       int32(member.DialTotal),
			DialFail:        int32(member.DialFail),
			LastOkMs:        unixMilliOrZero(member.LastOK),
			LastProbeMs:     unixMilliOrZero(member.LastProbe),
			CooldownUntilMs: unixMilliOrZero(member.CooldownUntil),
			LastError:       member.LastError,
			Priority:        int32(member.Priority),
			Streak:          int32(member.Streak),
			LastFailureMs:   unixMilliOrZero(member.LastFailure),
			FirstByteMs:     int32(member.FirstByteMs),
			PassiveAnswered: int32(member.PassiveAnswered),
			PassiveFailed:   int32(member.PassiveFailed),
			RecentAnswered:  int32(member.RecentAnswered),
			RecentFailed:    int32(member.RecentFailed),
			SuspectUntilMs:  unixMilliOrZero(member.SuspectUntil),
		})
	}
	return out
}
