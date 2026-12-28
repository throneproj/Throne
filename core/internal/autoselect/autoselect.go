// Package autoselect finds a box's auto selectors and applies the apps' actions to them.
package autoselect

import (
	"github.com/sagernet/sing-box/adapter"
	"github.com/sagernet/sing-box/protocol/group"
	"github.com/sagernet/sing/common"
	E "github.com/sagernet/sing/common/exceptions"
)

// In config order.
func Of(outbounds adapter.OutboundManager) []group.AutoSelectorGroup {
	var selectors []group.AutoSelectorGroup
	for _, outbound := range outbounds.Outbounds() {
		if selector, isAuto := outbound.(group.AutoSelectorGroup); isAuto {
			selectors = append(selectors, selector)
		}
	}
	return selectors
}

// Act: "recheck" re-probes every member now; "select" pins member, and an empty member hands the group back to
// automatic selection. An empty tag applies the action to every selector.
func Act(selectors []group.AutoSelectorGroup, tag, action, member string) error {
	if len(selectors) == 0 {
		return E.New("no auto selector is running")
	}
	if tag != "" {
		selectors = common.Filter(selectors, func(selector group.AutoSelectorGroup) bool { return selector.Tag() == tag })
		if len(selectors) == 0 {
			return E.New("no auto selector with tag ", tag)
		}
	}
	switch action {
	case "recheck":
		for _, selector := range selectors {
			selector.CheckOutbounds()
		}
	case "select":
		for _, selector := range selectors {
			if !selector.SelectOutbound(member) {
				return E.New("no member ", member, " in group ", selector.Tag())
			}
		}
	default:
		return E.New("unknown auto selector action: ", action)
	}
	return nil
}
