# Set up YouTube

[← Back to the start page](README.en.md) · [Deutsch](YOUTUBE.md)

Chat, commands and the automatic stream use the YouTube Data API v3 with **your own Google Cloud project** – there are no
shared keys:

1. Create a project at <https://console.cloud.google.com> and enable the **YouTube Data API v3**.
2. Under *Google Auth Platform*, enter an app name and support email, choose **External** as the audience and add the
   channel’s Google account as a test user.
3. Create an OAuth client of type **Desktop app**.
4. In the **FilMaNH** window under *YouTube*, enter the client ID and secret, turn on *Allow writing answers to the chat*
   (needed for answers and for creating broadcasts) and click **Sign in to YouTube**.

Good to know:

- While the Google project is in *Testing* status, the sign-in expires after 7 days. The plugin warns you a day ahead;
  then just sign in again.
- Google allows 10,000 units a day. Reading the chat once costs 5, creating a broadcast about 5, the thumbnail 50. The
  plugin spreads the quota over the expected length of the stream.
- For the automatic start, no account may be connected in OBS under *Settings › Stream* – otherwise OBS asks for a
  broadcast set up by hand. After *Disconnect Account*, quit and restart OBS once. The plugin enters the stream key by
  itself (button *Set up stream key now*).
