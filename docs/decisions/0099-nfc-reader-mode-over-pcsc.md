# 0099: NFC reader mode over the PC's contactless smart-card reader (devices track)

Status: proposed, 2026-12-14. Phase 1 (the PC/SC layer: reader discovery, ISO-DEP tag
discovery and transceive, host contracts and a manual probe) is implemented in
`compat/devices/nfc/` and not yet linked into the runtime. Phases 2-4 (framework classes,
the unprotected runtime, the protected-runtime broker) need a maintainer decision on the
open questions below before they start. Until then `NfcAdapter.getDefaultAdapter` stays
`null` and no `android.hardware.nfc*` feature is reported.

## Context

Gesher has no NFC service. `android.nfc.NfcAdapter` is a compatibility class whose
`getDefaultAdapter` returns `null`, Android's no-hardware answer, `NfcFrameworkInitializer`
registers nothing, `Tag` cannot be constructed, and `docs/system-features.md` lists
`android.hardware.nfc*` as not reported. The NDEF data classes are AOSP's own
(`docs/research/ndef-data-contracts-2026-11-13.md`).

Applications that read contactless cards cannot run their main operation. A user-reported
case is an Israeli public-transport top-up app (Rav-Kav Online): its Cordova plugin asks
`isNfcEnabled` right after start and the app then reports that no NFC component exists.
The app's logs show nothing after that question, so what it uses next (reader mode or
foreground dispatch, which tag technologies) is not observed; transit cards of this kind
are publicly described as Calypso cards (ISO/IEC 14443 Type B), which Android apps reach
through `IsoDep`. That is the minimum this record targets; the app itself still has to be
observed once an adapter exists.

What Windows offers:

- **PC/SC (`winscard.dll`, the Smart Card service).** Contactless readers, both USB CCID
  readers and laptop NFC controllers driven by Windows' NFC class extension, present a card
  in the field as a smart card. PC/SC Part 3 defines how: the reader builds an ATR
  (`3B 8n 80 01 <historical bytes> TCK`; storage cards carry RID `A0 00 00 03 06` with a
  standard and card-name byte), answers the `FF CA 00 00 00` GET DATA pseudo-APDU with the
  UID (PUPI for Type B), and exchanges ISO/IEC 7816-4 APDUs with ISO-DEP cards over
  `SCardTransmit`. This is exactly Android's `IsoDep.transceive` contract.
- **`Windows.Devices.SmartCards` (WinRT).** The same readers, plus `SmartCardReader.Kind`
  (`Nfc` for NFC class-extension readers) and `SmartCardConnection.TransmitAsync`. It needs
  the `sharedUserCertificates` capability in an AppContainer and adds nothing for
  transceive; it may help to classify readers (open question 1).
- **`Windows.Networking.Proximity` (ProximityDevice).** NDEF publish/subscribe between
  devices and NDEF tag messages. It exposes neither a tag's UID nor APDU exchange, so it
  cannot back reader mode or `IsoDep`; at most it could later back NDEF-only paths. Not used.

Many PCs have no NFC reader Windows can use. A laptop's security chip may expose only a
contact slot (for example "... Contacted SmartCard 0"), and laptop NFC hardware that is
present may be off in firmware setup. CONTRIBUTING.md requires that such a PC keeps
Android's no-NFC behaviour.

## Decision

### What backs NFC

Android's NFC reader mode is backed by the PC's contactless smart-card reader through
PC/SC. Phase 1 covers ISO/IEC 14443-4 (ISO-DEP) cards, Android's `IsoDep`:

- **An adapter exists only while Windows exposes a contactless reader.** A reader counts
  when its PC/SC name identifies a contactless interface: the words "Contactless", "PICC",
  "NFC" or a "CL" word, and never "Contacted", "Contact" or "SAM"
  (`IsContactlessReaderName`). A contact slot is never presented as NFC. A contactless
  reader whose name does not say so is not counted; see open question 1.
- **Only a contactless ISO-DEP card is a tag.** Discovery connects exclusively over T=1,
  parses the ATR as PC/SC Part 3 builds it (`ParseAtr`, TCK checked), and delivers a tag
  only for an ISO/IEC 14443-4 card. Storage cards (MIFARE Classic and Ultralight, FeliCa,
  ISO 15693) and any non-contactless ATR are left untouched and are not delivered in this
  phase: Android's `NfcA`/`MifareClassic`/`NfcF`/`NfcV` need raw frames that PC/SC readers
  expose only through vendor-specific commands.
- **Discovery sends nothing to the card.** Connecting powers the card, as entering a
  phone's field does; the only command is the reader's GET DATA for the UID. When a reader
  does not answer it, the tag's id is empty rather than invented. A card is delivered once
  per arrival (the reader's insertion count tells a swapped card from the same one) and
  again only after it leaves and returns.
- **Transceive is the application's own exchange.** The command APDU goes to the card
  unchanged and the card's full answer, data and status word, comes back unchanged.
  Commands with class byte `FF` are refused, not forwarded: PC/SC readers execute that
  class themselves (load keys, change configuration, send raw frames), while `IsoDep`
  addresses the tag. APDUs longer than 261 bytes are refused, and
  `isExtendedLengthApduSupported` stays false, because PC/SC has no portable way to learn a
  reader's limit. Reader control codes (`SCardControl`) are never reachable from an app.
- **The card is reset when its tag is released** (the app disables reader mode, its
  activity pauses, or it releases the tag), so a selected application or an authenticated
  secure session never outlives the app that set it up. Another app on the same card starts
  from a fresh card, as it would after the card left a phone's field.

The PC/SC calls sit behind a `Backend` interface (`compat/devices/nfc/pcsc.h`). The only
production backend is `WinScardBackend()` (`pcsc_win.cc`). Tests define their own backend
inside the test executable; unlike the Bluetooth and camera test backends, no fake PC/SC
backend is linked into Gesher or selectable by an environment variable, so ordinary apps
can never see a synthetic reader or tag.

### Where PC/SC is called: the broker boundary

`SCardEstablishContext` runs in the desktop user's Windows session and identity: the
readers, and any card the user presents, belong to that user, and an AppContainer cannot be
expected to reach the Smart Card service (it is not granted to Gesher's AppContainers and
this must not be widened).

- **Unprotected runtime (the desktop user's own process).** The app process calls PC/SC
  itself, as the unprotected camera calls Media Foundation.
- **AppContainer and protected runtime (v0.4).** The app process never calls PC/SC. It asks
  binderd over a new binder-wire opcode, as `OpenCamera` does. binderd authenticates the
  peer (`AuthenticateBroker`, role `kApplication`) and asks system_server's policy over the
  capture-policy channel with the uid and installation taken from the authenticated peer.
  The device work runs in the closed WTS-user host that already serves the camera and
  microphone (`desktop_media_host.cc`, launched by the authority's `LaunchDesktopMedia` as
  the desktop user), as a new `desktop_media_wire::Kind::kNfc` with `Check::kNfcStart`,
  `kNfcCheck` and `kNfcFinish`. The host gets only its data and policy pipes, re-checks the
  policy while a tag is held (as `ServeBrokeredCamera` does every 50 ms) and resets the card
  when the policy no longer allows it.
- **The wire carries only the reader-mode operations:** start/stop polling with the
  requested technology flags, a discovered tag (id, ATR-derived properties, an opaque tag
  serial), transceive (serial, APDU) and its answer or error, presence, release. It never
  carries reader names chosen by the app, `SCardControl`, CLA `FF` APDUs or a raw
  `SCARDHANDLE`.

### Framework surface (phase 2)

Replacing the compatibility classes in `app/java/android/nfc/`:

- `NfcFrameworkInitializer` moves from `app/compat-java` to `app/java` and registers
  `Context.NFC_SERVICE` → `NfcManager`, as `BluetoothFrameworkInitializer` does.
- `NfcAdapter.getDefaultAdapter(Context)` returns an adapter only when
  `PackageManager.hasSystemFeature(FEATURE_NFC)`, which is reported only while a
  contactless reader is present at system_server start (as Bluetooth and camera features
  are probed once); otherwise `null`, unchanged. `isEnabled()` is true while that reader is
  present and the Smart Card service answers; there is no Gesher switch to turn it on, so
  `ACTION_NFC_SETTINGS` stays unresolved (ADR 0087).
- `enableReaderMode(activity, callback, flags, extras)` / `disableReaderMode(activity)`:
  per-activity, active only while that activity is resumed and Gesher's window is in the
  foreground (`ActivityTaskManagerService.topResumedUid`/`ownsForegroundProcess`),
  suspended on pause and resumed on resume, as Android's `NfcActivityManager` does. Polling
  runs only while some activity of the app holds reader mode. `FLAG_READER_NFC_A` or
  `FLAG_READER_NFC_B` must be requested; tags are delivered on a binder thread, as on
  Android. `FLAG_READER_NO_PLATFORM_SOUNDS` is accepted (Gesher plays none).
- `Tag`: a real `getId()`, `getTechList()` = `{"android.nfc.tech.IsoDep"}` in phase 2,
  parcelable within the app's process (its parcel names a tag serial that only the
  process's own NFC client resolves).
- `android.nfc.tech.TagTechnology`, `BasicTagTechnology` and `IsoDep` (`get`, `connect`,
  `close`, `isConnected`, `transceive`, `getMaxTransceiveLength` = 261,
  `setTimeout`/`getTimeout`, `getHistoricalBytes`, `getHiLayerResponse`,
  `isExtendedLengthApduSupported` = false). `TagLostException` when the card left.
- `enableForegroundDispatch` (phase 3): `ACTION_TECH_DISCOVERED`/`ACTION_TAG_DISCOVERED`
  delivered to the resumed activity's `PendingIntent` with `EXTRA_TAG` and `EXTRA_ID`.
  Manifest tag dispatch to non-running apps, Android Beam, HCE (`CardEmulation`), NFC-F/V,
  MIFARE and `Ndef` stay unsupported until separately decided.

Whether a Type A or Type B card is in the field is not portable PC/SC information: the ATR
of an ISO-DEP card does not say. Phase 2 therefore reports `IsoDep` without `NfcA`/`NfcB`
rather than guessing; `getHistoricalBytes` returns the ATR's historical bytes (open
question 2).

### Permissions, consent and lifecycle

- `enableReaderMode`, `enableForegroundDispatch` and every tag operation require
  `android.permission.NFC` (a normal permission granted when declared, as on Android),
  checked in system_server for the authenticated uid (`checkUidPermission`), in the policy
  call that starts polling and again on every brokered check.
- Polling and tag access are foreground-only: the policy allows them only while the app
  holds the top resumed activity; leaving the foreground stops polling and releases (resets)
  any held card.
- Only one app polls at a time (the top resumed one); a card is connected exclusively by
  the app that received it.
- Nothing is logged about card contents; diagnostics record only reader names,
  classification and status codes.

### Honesty and failures

- No contactless reader: `getDefaultAdapter` is `null`, no NFC feature. A reader removed
  while an app runs: `isEnabled()` becomes false and `ACTION_ADAPTER_STATE_CHANGED`
  (`STATE_OFF`) is broadcast; Gesher never reports `STATE_ON` without a reader.
- Smart Card service stopped or denied: the adapter is disabled, not faked.
- A card Gesher cannot present (storage, Type F/V, unresponsive) is not delivered at all,
  rather than delivered with technologies it does not have.
- Transceive failures surface as `IOException`/`TagLostException`, never as an invented
  status word.

## Alternatives considered

- **Windows.Networking.Proximity.** No UID, no APDUs: cannot back reader mode or IsoDep.
- **Calling PC/SC from the AppContainer.** Would need the Smart Card service opened to
  every app container, and gives an app every reader and `SCardControl`. Rejected.
- **Counting every PC/SC reader as NFC.** A contact slot would appear as NFC hardware.
  Rejected (CONTRIBUTING.md, honest capabilities).
- **A fake PC/SC backend selectable by an environment variable**, as Bluetooth has. Kept
  out of production binaries; tests own their backend.
- **Guessing NfcA/NfcB from the ATR length.** Type A ATS historical bytes can have any
  length, including Type B's eight. Rejected.

## Consequences

- On a PC with a contactless PC/SC reader (USB, or laptop NFC enabled in firmware), apps
  using reader mode with `IsoDep` can read and write ISO-DEP cards through it.
- On a PC without one, nothing changes for applications.
- Apps that need `NfcA`/`NfcB` objects, MIFARE, NDEF tags, foreground dispatch (until
  phase 3) or card emulation still find those unavailable.
- The desktop media host gains an NFC kind; its policy and audit surface grow accordingly.

## Phases

1. **Done:** `compat/devices/nfc/pcsc.h`, `pcsc_win.cc`, `nfc_reader.h/.cc`;
   `tests/native/nfc_reader_test.cc` (CI native shard); `tests/native/nfc_reader_probe.cc`
   (manual).
2. **Framework and unprotected runtime:** `compat/devices/nfc/nfc_jni.cc` (natives
   `nativeReaders`, `nativeStart`, `nativeNextTag`, `nativeTransceive`, `nativePresent`,
   `nativeRelease`, `nativeCancel`, registered from `devices_jni.cc`'s
   `register_gesher_devices`); add the sources to `framework_runtime` in
   `devices.cmake` and link `winscard`; `app/java/com/gesher/server/WindowsNfc.java`
   (natives); `NfcAdapter`, `NfcManager`, `Tag`, `TagLostException`, `tech/TagTechnology`,
   `tech/BasicTagTechnology`, `tech/IsoDep`; `NfcFrameworkInitializer` moved to `app/java`;
   `PackageManagerService.addNfcFeatures` (feature `android.hardware.nfc` only, at start);
   `docs/system-features.md` (move the row to Reported), `docs/devices.md`;
   `tests/dex-services/gesher/services/NdefDataContractTest.java` hardware contracts
   updated (null adapter without a reader) and a new `NfcReaderModeContractTest` over a
   test-only Java backend; `PackageServiceQueriesTest` keeps `FEATURE_NFC` in its
   never-claimed list only when the probe finds no contactless reader (CI runners have
   none).
3. **Protected runtime:** `binder_wire.h` opcode, `binder.cc` `OpenNfc`, `binderd.cc`
   `ServeNfc` (→ `ServeDesktopMedia`), `desktop_media_wire.h` `Kind::kNfc` and `Check`
   values, `desktop_media_host.cc` branch calling a new `ServeBrokeredNfc`
   (`compat/devices/nfc/brokered_nfc.cc`, `#ifdef GESHER_NFC_BROKER_HOST`),
   `ProtectedNfcPolicy.java` (permission, foreground, installation) wired in
   `Services.create` next to `ProtectedCameraPolicy`; `desktop_media_host_test` cases for the
   new kind; foreground dispatch.
4. **Later, each separately decided:** NfcA/NfcB properties, Type 4 NDEF (read-only
   `Ndef` over ISO-DEP), MIFARE/storage cards for readers with a known command set.

## Verification

Phase 1: `nfc_reader_test` (68 checks: reader classification, ATR parsing, discovery,
once-per-arrival delivery, reader arrival and removal, cancel, contact slots never connected, storage
and contact cards untouched, transceive forwarding, CLA `FF`/length refusal, lost tags,
reset on release), built with MSVC and with mutation runs that fail it.
`nfc_reader_probe` without arguments on a PC whose only reader is a contact slot lists it as
"not NFC" and reports the adapter absent, connecting to nothing. Not yet verified: the
LLVM-MinGW build, a contactless reader, a real ISO-DEP card, anything in ART.

## Open questions for maintainers

1. **Reader classification.** Name words miss contactless readers that do not say so in
   their PC/SC name (for example ACS ACR122U, "ACS ACR122 0"). Should Gesher also use
   WinRT `SmartCardReader.Kind == Nfc`, a list of known reader models, or let the user mark
   a real reader as contactless in the Control Center (describing real hardware, like a
   camera's mounting)?
2. **NfcA/NfcB.** Report `IsoDep` alone, or add `NfcA`/`NfcB` only for readers whose
   vendor-specific commands reveal the card type?
3. **Reset on release.** Resetting the card when a tag is released isolates apps from each
   other; is a reset acceptable for apps that release and re-acquire the same tag (Android
   keeps the card powered while it stays in the field)?
4. **Exclusive connection.** Windows' own smart-card plug-and-play may hold a card briefly;
   discovery retries on sharing violations. Is exclusive access for the receiving app the
   desired policy?
5. **Scope.** Is backing `IsoDep` with a USB contactless reader the user attaches "the PC's
   real equivalent" of a phone's NFC, needing no listed adaptation? (This record assumes
   yes: the operation, reading the card the user presents, is the same.)
