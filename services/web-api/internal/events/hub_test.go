package events

import (
	"testing"
	"time"
)

func TestHubUserRoutingBroadcastAndUnsubscribe(t *testing.T) {
	hub := NewHub()
	chU1, unsubU1 := hub.Subscribe("u1", false)
	chU2, unsubU2 := hub.Subscribe("u2", true)
	defer unsubU1()
	defer unsubU2()

	users := hub.ConnectedUsers()
	if len(users) != 2 {
		t.Fatalf("expected 2 connected users, got %+v", users)
	}

	hub.PublishToUser("u1", "ticket.pending_count", map[string]int{"count": 3})
	select {
	case ev := <-chU1:
		if ev.Type != "ticket.pending_count" || ev.ID == "" {
			t.Fatalf("unexpected u1 event: %+v", ev)
		}
	case <-time.After(time.Second):
		t.Fatal("timed out waiting for u1 event")
	}

	select {
	case ev := <-chU2:
		t.Fatalf("u2 should not receive u1-targeted event: %+v", ev)
	case <-time.After(30 * time.Millisecond):
	}

	hub.Broadcast("driver.updated", map[string]string{"driverKey": "dameng"})
	for _, ch := range []<-chan Event{chU1, chU2} {
		select {
		case ev := <-ch:
			if ev.Type != "driver.updated" {
				t.Fatalf("expected driver.updated, got %+v", ev)
			}
		case <-time.After(time.Second):
			t.Fatal("timed out waiting for broadcast")
		}
	}

	unsubU1()
	if got := hub.ConnectedUsers(); len(got) != 1 || got[0].UserID != "u2" {
		t.Fatalf("expected only u2 connected after unsub, got %+v", got)
	}
}
