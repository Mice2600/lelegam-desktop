/*
Lelegam fork — compile-time configuration flags.

Toggle a feature by flipping its #define between 1 (on) and 0 (off), then
re-configure + rebuild (scripts/desktop_configure.bat, scripts/desktop_build.bat).
*/
#pragma once

// When 1, the client stops enforcing channel/message restriction reasons, so
// channels that the server marks with a restriction ("This channel can't be
// displayed on official apps…") open normally instead of showing that dialog.
//
// This is purely the advisory restriction-reason path. It does NOT affect the
// 18+ sensitive-content blur, which is a SEPARATE flag below.
#define LELEGAM_IGNORE_RESTRICTIONS 1

// When 1, sensitive (18+) media is shown inline instead of being blurred/hidden
// behind a "sensitive content" spoiler. This is deliberately a separate switch
// from LELEGAM_IGNORE_RESTRICTIONS so the two can be toggled independently.
#define LELEGAM_SHOW_SENSITIVE 1

// When 1, on login the client asks Telegram's SERVER to enable NSFW content on
// the account (account.setContentSettings), the way Nicegram's "unblock bot"
// does. This makes the server DELIVER restricted-but-not-banned content that it
// otherwise withholds. It permanently changes a server-side account setting and
// only works if the account is allowed to (region/age); the outcome is logged.
#define LELEGAM_ENABLE_NSFW_ACCOUNT 1

// When 1, removes the client-side Premium gate that blocks inserting animated /
// custom (premium) emoji into the message input. You can then pick any custom
// emoji from the panel and drop it into your message. NOTE: actually SENDING a
// premium custom emoji to others without Premium is enforced by Telegram's
// SERVER for most emoji (group/free emoji work; others may downgrade to their
// plain fallback for recipients).
#define LELEGAM_ALLOW_PREMIUM_EMOJI 1

// When 1, the client reports the account as Premium (Session::premium() -> true)
// so ALL client-side Premium gates unlock at once: animated custom emoji in the
// input AND in reactions, premium stickers, locked emoji sets, etc. This only
// changes CLIENT behavior — Telegram's SERVER still enforces real Premium for
// things like delivering premium emoji/reactions to other users, so some
// actions may be attempted and quietly rejected server-side.
#define LELEGAM_FAKE_PREMIUM 1

// When 1, enables "local follow": a Follow button on public channels/groups that
// makes THIS client behave as if the account joined (the peer appears in the chat
// list, opens normally, and receives new messages via background polling) WITHOUT
// ever sending channels.joinChannel. Because no membership/dialog is created
// server-side, the same account on OTHER Telegram clients never shows the peer —
// it is a purely local, secret subscription.
//
// Mechanics: a new ChannelDataFlag::LocalFollow makes amIn() report true locally
// (kept out of the server-sync flag mask so refreshes can't clear it); the set of
// followed peers is persisted per-account (with access_hash) and re-applied on
// launch; new messages are pulled by a background updates.getChannelDifference
// poller (the server pushes channel updates only to real members). Followed peers
// are kept READ-ONLY (composer disabled, no auto-read) so nothing can be sent or
// acknowledged that would leak the follow to the server.
#define LELEGAM_LOCAL_FOLLOW 1
