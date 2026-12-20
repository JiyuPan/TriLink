# Security and privacy

## Reporting

For this beta, use **Security → Report a vulnerability** if private vulnerability reporting is enabled for the repository. If it is unavailable, ask the maintainer for a private contact method using a general issue. Keep the report itself private. Do not post pairing codes, URLs containing fragments, device identifiers, signing files, audio, video or sensitive logs.

Include the Windows and Android versions, TriLink versions on both ends, selected channels, the impact and minimal reproduction steps. Only test with devices and accounts you control. The current beta is the maintenance target. No response deadline is guaranteed.

## Trust boundaries

- USB debugging grants the authorized computer broad access to Android. Use a trusted PC and cable, review the phone prompt, and revoke debugging authorization when no longer needed.
- The Windows service binds to loopback on port 18765 when requested. Android uses ADB reverse forwarding. The app uses local HTTP and WebSockets, separate random credentials, pairing approval and a limited reconnect window. It does not provide application-layer end-to-end encryption. A compromised host, phone or local account is outside this protection.
- Verify both devices and requested channels before accepting a pairing. The camera and microphone require Android consent. Closing the Windows window hides it in the tray. Disconnect or exit to stop a session. A brief interruption may resume an already authorized session.
- Browser control links grant access to the running host. They can appear in browser state or launch arguments. The application removes the fragment from the address bar and uses tab storage. Do not share the URL or screenshots of it. Exit the desktop app to invalidate that host session.
- The Windows tool check inspects local ADB file presence and executable type. The phone check detects the enabled package name. Neither proves software provenance. Keep the program directory, SDK and PATH under your control. Obtain tools and drivers from their publishers.
- Playback capture may include other applications. Do not route a player into VB-CABLE while it carries microphone audio. Local applications may read virtual audio or video outputs. Use the channels only with consent from affected people.

## Builds and releases

The Windows binary is unsigned. Verify the release hashes against trusted values before running. Checksums distributed beside a download help detect corruption but cannot prove publisher identity. The Android companion is signed separately. Its public certificate fingerprint and release checks are documented in [Releasing](docs/RELEASING.md).

Keep production signing keys, backups and passwords offline and separate from the source tree. Never provide them to pull requests or test jobs. Automated builds need no publishing credentials. CI tests use mock data without a phone.

Before publishing a fork, replace the application identity, branding and signing policy as appropriate. A different signing key cannot update the existing app in place.
