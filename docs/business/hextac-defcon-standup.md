# HexTac — Two-Week Web/Social Stand-Up Plan (by DEFCON)

**Prepared:** 2026-07-29 (rev. per coordinator updates) · **Target:** live and pointable-to at DEFCON (~2 weeks out)
**Scope owner:** business planner (operations). Marketing lead owns brand/copy/positioning — this doc does NOT.
**Fixed scope (do not trim):** three pillars — (1) cybersecurity consulting/pentesting, (2) physical hacking tools (flagship PROJECT BEE), (3) Tactigoth apparel. Surfaces: **website, Discord, Patreon, X, maybe Bluesky.**

**Locked facts (from owner):**
- **Domain already purchased: `hextac.net`.** No domain-selection step — the website task is "deploy a landing page onto `hextac.net`."
- **Canonical name/handle target: `hextac` / `hextactical`.**
- **LLC registration is imminent (not yet filed/complete).** Legal flags below are sequenced around the LLC landing, not whether to form one.

> Rough numbers are labelled rough. I am not a lawyer or accountant — items flagged **[PRO]** need a qualified professional before they go live.

---

## 0. The one rule that orders everything

**Claim the name everywhere BEFORE announcing anywhere.** A single inconsistent handle (or worse, someone squatting `hextac` while you dither) undermines a brand whose whole pitch is competence. Handle reservation is the true critical path — it is fast, free-ish, and blocks every downstream "point people here" moment. Do it in one sitting, today. (Domain is already secured, which removes the one paid dependency — good.)

Everything else (site content, Discord channels, Patreon tiers) can be improved after DEFCON. **Handles cannot be re-done cheaply.**

---

## 1. Critical path (what unblocks what)

```
[A] Confirm canonical handle: hextac / hextactical ──┐
                                                     │
                                                     ▼
[B] Reserve handle on ALL platforms  ──► [D] Deploy landing page onto
        (X, Bluesky, Discord,                hextac.net (host + DNS —
         Patreon, IG/GitHub defensively)      domain ALREADY owned)
                                                     │
                        ┌────────────────────────────┼───────────────────┐
                        ▼                            ▼                   ▼
                 [E] Discord server          [F] Patreon page*    [G] X + Bluesky
                     (channels, roles)           *DRAFT only —      profiles fleshed
                        │                         hold payouts       out, pinned post
                        │                         for LLC+bank [PRO]  │
                        └────────────────────────────┼───────────────────┘
                                                     ▼
                                          [H] Cross-link everything
                                             (site = hub, bios → hextac.net)
                                                     │
                                                     ▼
                                          [I] Soft pre-DEFCON post → GO
```
*Step [C] "buy domain" is DONE — `hextac.net` is owned. The website task is deploy-only.*

**Must exist before you can "point people to it" at the con (the DEFCON cut line):**
- Canonical handle secured everywhere (A, B)
- Domain live with a one-page landing site that names all three pillars + links out (C, D)
- X profile complete + one pinned post (G)
- Discord server that a stranger can join via invite link and not see chaos (E)

**Nice-to-have by DEFCON, fine to finish after:**
- Patreon actually collecting money (blocked on entity/tax — see §5) — a "coming soon" is enough for the con
- Bluesky beyond a claimed handle
- Multi-page website, blog, product pages, shop

---

## 2. Two-week sequence

Assume today = Day 0 (Wed 2026-07-29). DEFCON ≈ Day 12–14.

| Days | Workstream | Owner | Gate / decision |
|------|-----------|-------|-----------------|
| 0 | **A + B** Confirm canonical handle (`hextac`, fall back to `hextactical`); reserve on X, Bluesky, Patreon, Discord, defensively GitHub/Instagram/TikTok even if unused | **Owner** (must create accounts / enter details) | GO: is `hextac`/`hextactical` clean across the board? If not, fallback ladder §3 |
| 1–2 | **D** Deploy single landing page onto **hextac.net** (domain already owned) — host per §4, point DNS/CNAME, enable HTTPS | You/marketing to build; Owner for host account | Milestone: `https://hextac.net` resolves with real content over HTTPS |
| 2–3 | **E** Discord: create server, minimal channel set, roles, rules, verification gate, vanity invite | Owner creates; you configure | Milestone: clean invite link works from a logged-out browser |
| 2–4 | **G** X + Bluesky: avatar, banner, bio (marketing copy), link to site, one pinned post | Owner owns login; marketing supplies copy | Milestone: profile looks intentional, not empty |
| 3–5 | **F** Patreon: page built in DRAFT, tiers drafted — **do NOT enable payouts until [PRO] review** (§5) | Owner; marketing tiers | Gate: entity/tax cleared? If no → publish as "coming soon," no billing |
| 4–5 | **H** Cross-link: every bio → site; site → all socials; Discord invite everywhere; consistent avatar/banner across all | You | Milestone: no dead ends, one visual identity |
| 5–7 | **Buffer / QA** mobile check, link check, spelling, HTTPS, join-flow test as a stranger | You | GO/NO-GO for soft launch |
| 7 | Soft pre-DEFCON post (marketing's call on timing/copy) | Owner/marketing | Public |
| 8–14 | Iterate, respond, print QR stickers/cards linking to site for the con floor | Owner | — |

**QR + physical:** print a simple card/sticker with the domain + a QR to the site. Cheapest highest-leverage con asset. Order by ~Day 5 to allow ship time (or find same-day print near the venue).

---

## 3. Name / handle consistency (real risk)

`hextac` and `hextactical` are short and desirable — **assume some are taken.** Decide a canonical string and a fallback ladder, then take whatever is consistently free.

**Claiming order (do in this order, same sitting):**
1. **X** (hardest to get a clean short handle; confirm `hextac` here first — it drives the fallback)
2. **Bluesky** (set handle to the domain `@hextac.net` — see below)
3. **Patreon** (URL slug)
4. **Discord** vanity URL (needs server Level 3 boost for custom vanity; until then use a normal invite code)
5. **GitHub / Instagram / TikTok** — defensive holds even if unused (GitHub is already `hextacindustries`)

*Domain is NOT in this list — `hextac.net` is already owned. That anchors the brand string; make the handles match it.*

**Fallback ladder (pick the first that's consistently free across 1–4):**
`hextac` → `hextactical` → `hextacind` / `hextacindustries` → `gethextac` / `hextac_hq` → `hextac.io`-style where the TLD carries the brand.

**Rules:**
- Same string everywhere beats a "better" string on only one platform. Consistency is the product.
- **Bluesky tip:** set your Bluesky handle to `@hextac.net` via a DNS TXT record — the domain already exists, so do this immediately; it doubles as verification and reinforces the domain as canonical.
- **Note on fallback:** if `hextac` is taken on X, fall the whole handle set to `hextactical` rather than splitting. The domain stays `hextac.net`, so a `hextactical` handle is a minor string mismatch — keep `hextac.net` visible in every bio so they read as one brand.
- Avoid hyphens/underscores if you can; they're the first thing people mistype at a con.
- The owner's existing GitHub is `hextacindustries` — factor that into the canonical choice for consistency.

---

## 4. Per-platform setup checklists

### Website (the hub — everything links here)
- **Goal for DEFCON:** ONE credible landing page. Names the company + three pillars, one line each, links to X/Bluesky/Discord/Patreon, an email capture is optional. Not a shop, not a blog.
- **Domain is done — `hextac.net` is owned.** This is a deploy-and-point-DNS job, not a domain hunt. Whatever host you pick, you'll add `hextac.net` as a custom domain and update DNS at the current registrar.
- **Fastest credible options (pick one):**
  - **Carrd** (~$19/yr Pro) — single-page, custom-domain support, live in an hour. Point `hextac.net` via the CNAME/A records Carrd gives you. **Recommended** for the two-week clock.
  - **Cloudflare Pages / Netlify / Vercel (free tier)** — deploy a single static HTML page, add `hextac.net` as custom domain, automatic HTTPS. Free, fast, no lock-in; best if you want a hand-built page. **Strong alternative**, especially if DNS is already on Cloudflare.
  - **GitHub Pages + a template** — free, owner already has GitHub (`hextacindustries`); add `hextac.net` as the custom domain in repo settings + a `CNAME` file. Slightly more hands-on.
- **Steps:** build the one page → add `hextac.net` as custom domain on the host → set the DNS records the host specifies at the registrar → confirm HTTPS cert issues (auto on all three) → verify on mobile.
- **Time:** 2–4 hrs build + DNS propagation (mins–few hrs). No purchase delay since the domain exists.
- **Owner-required:** host account (free tiers still need his login) + access to the domain's DNS/registrar to set records.
- **Cut for now:** product/shop pages, blog, per-pillar subpages, custom email (info@) — a forwarding alias is enough.

### Discord
- **Steps:** create server → template: `#welcome`/`#rules`, `#announcements` (read-only), `#general`, one channel per pillar (`#project-bee`, `#tactigoth`, `#consulting-inquiries`), `#support`. Set **Community** mode ON (unlocks rules screening + welcome screen). Add a verification gate (Discord's built-in "Verified email/phone" + a rules-accept role) to blunt spam. Create a non-expiring invite link.
- **Time:** 1–2 hrs.
- **Owner-required:** account + server ownership; MFA on (required to moderate).
- **Cut for now:** bots, elaborate role hierarchies, leveling, custom vanity URL (needs boosts). One clean invite code is fine.

### X
- **Steps:** create/secure handle → avatar + banner (marketing) → bio with site link → pin one post → turn on 2FA. Consider (optional, ~$8/mo) verification for the checkmark + edit + longer posts if it helps con credibility — owner's call, not required.
- **Time:** 30–60 min.
- **Owner-required:** account, phone verify, payment if going Premium.

### Bluesky
- **Steps:** claim handle → set handle to your domain via DNS TXT (verification + consistency) → avatar/banner/bio matching X.
- **Time:** 20–40 min (plus DNS).
- **Owner-required:** account. Low priority beyond claiming — safe to finish after DEFCON.

### Patreon  **[PRO — see §5]**
- **Steps:** create creator account → build page + tiers in DRAFT → connect payout/bank **only after entity + tax review**. For DEFCON, publish a minimal "coming soon" page or keep it draft and don't advertise billing.
- **Time:** 1–2 hrs page; payout setup gated on legal/tax.
- **Owner-required:** account, and eventually bank/tax details (do not enter until cleared).
- **Cut for now:** actually charging patrons. Reserve the name; monetize after the entity exists.

---

## 5. Legal / entity flags — **confirm with a qualified professional**

I am not a lawyer or accountant. These are flags, not advice. **The LLC is being registered but is not yet filed/complete** — so the question is no longer *whether* to form an entity, it's *what to hold until it lands*. The safe pattern: stand up presence now; gate every money-moving and contract-signing action behind "LLC formed + business bank account open."

- **Business name "Hex Tactical Industries":** presenting the brand publicly is fine now. But confirm the LLC's registered name matches how you're marketing (and whether a DBA/assumed-name filing is needed for "HexTac"/"Tactigoth" as trade names). Also run a trademark/clearance check — "Tactical"/tactical-adjacent marks are crowded. **Confirm with a qualified attorney**, ideally the same one filing the LLC so the name is right the first time.
- **Patreon payouts:** page and tiers can be built in draft now, but **do not connect a bank/enable billing until the LLC + business bank account exist.** Taking recurring money into a personal account pre-LLC commingles funds and muddies the tax picture the LLC is meant to clean up. **Confirm with a qualified accountant/attorney.** → Operational takeaway: Patreon = reserve + draft now, enable billing the week the LLC/bank clear.
- **Selling apparel (Tactigoth):** same gate — hold the shop until the LLC/bank exist, then register for sales tax where required. Sales-tax / economic-nexus obligations vary by state and volume; a platform (Shopify/Etsy/print-on-demand) may collect but doesn't erase registration duties. **Confirm with a qualified accountant.** → Not in the DEFCON critical path anyway; skip the shop for now.
- **Consulting / pentesting as a service:** the highest-liability pillar, and the one most dangerous to do pre-LLC because personal liability isn't shielded yet. Needs the LLC in place, written engagement contracts, a **signed authorization-to-test / scope-of-work** before ANY testing, liability caps, and likely professional/cyber liability insurance. **Confirm with a qualified attorney.** → For DEFCON, "inquiries welcome," not "we're engaged and testing." Do not accept a live engagement — or sign anything — off a con handshake, and especially not before the LLC lands.
- **General:** don't collect emails/PII without a basic privacy note; don't imply certifications/affiliations you don't hold.

**Bottom line for two weeks:** you can legally *stand up presence and take interest* right now. Everything that moves money or creates liability — Patreon billing, apparel sales, consulting contracts — waits behind the imminent **LLC + business bank account**. Build those surfaces in draft so they flip on the day the entity clears, not weeks after.

---

## 6. What to deliberately SKIP before DEFCON

- Multi-page website, blog, SEO, product spec pages, e-commerce/shop
- Patreon billing, tier art, founder perks fulfilment
- Discord bots, leveling, elaborate roles, vanity URL
- Email newsletter platform, custom transactional email
- Logo system / full brand guide (marketing's call, but not a blocker for going live)
- Any live consulting engagement or paid apparel order

These add zero to "point people to a credible presence at the con" and burn the two-week clock.

---

## 7. Rough cost view (two weeks)

| Item | Rough cost |
|------|-----------|
| Domain (`hextac.net`) | **already owned — $0 additional** |
| Landing host (Carrd Pro) | ~$19/yr (or $0 on Cloudflare Pages / Netlify / GitHub Pages) |
| X Premium (optional) | ~$8/mo, optional |
| QR cards/stickers for con | ~$20–60 |
| Discord / Bluesky / Patreon accounts | $0 to stand up |
| **Total to be live** | **~$20–90**, mostly owner-paid, one sitting |

Everything expensive (LLC formation fees, insurance, shop) sits with the imminent-LLC track, not this two-week stand-up.
