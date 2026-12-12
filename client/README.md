# Header Distribution Center: Client-side

The client-side of the server where users can get their personalized header for `RT-Radio`.

## Setup

1. Copy `.env.example` to `.env.local`.
2. Set `VITE_SUPABASE_URL` and `VITE_SUPABASE_PUBLISHABLE_KEY` to the values from
   your Supabase project.
   The contact details and localized public contact page are in
   `public/contact.html`.
3. Run `npm install`.
4. Run `npm run dev`.

## Testing

Run the automated test suite once with `npm test`, or use `npm run test:watch`
while developing. Tests run in jsdom and mock Supabase, so they do not require project
credentials or make network requests. Test files
are collected in `tests/`,
grouped into `app/`, `auth/`, `components/`, `pages/`, and `lib/`.

## Usage

1. **Enter the site.**
2. **Sign up**
    - Optionally provide a phone number for account metadata.
3. **Sign in**
    - The home page loads the user's assigned headers and their cached GitHub
      release metadata (`headers.github_cache`) in a single query on
      `user_headers`, which embeds each assignment's `headers` row. The browser
      never calls the GitHub API.
    - Cards show the GitHub release title. The info dialog includes its notes (rendered as Markdown),
      tag, release date, and uploaded assets; the card download link downloads
      the release source ZIP.
4. **Manage your account**
    - Open **Account** to update your Supabase Auth email address or password.
      Email changes may require confirmation based on your Supabase settings.
5. **Install a header**
    - Open **Guide** from the app menu for Arduino IDE ZIP installation and
      PlatformIO project-library setup instructions.
6. **Choose a language**
    - English, Hebrew, Russian, and Arabic are available. The app follows the
      browser's preferred language on first visit (English when unsupported)
      and remembers a language selected from the language menu.

The app relies on row-level security policies for `user_headers` and `headers`
to restrict the list of assigned headers and their release metadata.
`headers.github_cache` is a trimmed copy of the GitHub release API response
(name, tag, notes, publish date and assets), kept up to date by the `sync` job
of the `Slave Header Release` workflow.
