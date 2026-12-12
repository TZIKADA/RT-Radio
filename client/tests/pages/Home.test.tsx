import { render, screen, waitFor, within } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import { MemoryRouter } from "react-router";

const supabaseMocks = vi.hoisted(() => ({
    from: vi.fn(),
    assignmentsSelect: vi.fn(),
    fetch: vi.fn(),
}));

vi.mock("../../src/lib/supabase", () => ({
    supabase: { from: supabaseMocks.from },
}));

import Home from "../../src/pages/Home";

// A cached copy of the GitHub "release" API response.
function release(overrides: Record<string, unknown> = {}) {
    return {
        name: "Main Header Release",
        tag_name: "v1.2.0",
        body: "Fixes\n- updates the main header",
        published_at: "2025-03-01T10:00:00Z",
        assets: [
            {
                name: "main-header-1.2.0.zip",
                size: 2048,
                content_type: "application/zip",
                browser_download_url:
                    "https://github.com/example/main-header/releases/download/v1.2.0/main-header-1.2.0.zip",
            },
        ],
        ...overrides,
    };
}

// A `user_headers` row with its embedded `headers` row, whose github_cache
// holds the cached release.
function assignment(id: string, overrides: Record<string, unknown> = {}) {
    return { headers: { id, github_cache: release(overrides) } };
}

describe("Home", () => {
    beforeEach(() => {
        vi.clearAllMocks();
        vi.stubGlobal("fetch", supabaseMocks.fetch);

        supabaseMocks.from.mockReturnValue({
            select: supabaseMocks.assignmentsSelect,
        });
        supabaseMocks.assignmentsSelect.mockResolvedValue({
            data: [assignment("header-1")],
            error: null,
        });
    });

    afterEach(() => {
        vi.unstubAllGlobals();
        vi.restoreAllMocks();
    });

    function renderHome() {
        return render(
            <MemoryRouter>
                <Home />
            </MemoryRouter>,
        );
    }

    async function openDetails(name: string) {
        const user = userEvent.setup();
        await user.click(
            await screen.findByRole("button", {
                name: `Release details: ${name}`,
            }),
        );
        return { user, dialog: screen.getByRole("dialog") };
    }

    it("loads assigned headers and their cached releases in a single query", async () => {
        const user = userEvent.setup();
        supabaseMocks.assignmentsSelect.mockResolvedValue({
            data: [
                assignment("header-1"),
                assignment("header-2", {
                    name: "Alternate Header Release",
                    tag_name: "v2.0.0",
                    assets: [
                        {
                            name: "alternate-2.0.0.zip",
                            size: 512,
                            content_type: "application/zip",
                            browser_download_url:
                                "https://github.com/example/alternate/releases/download/v2.0.0/alternate-2.0.0.zip",
                        },
                    ],
                }),
            ],
            error: null,
        });
        renderHome();

        expect(
            await screen.findByRole("heading", {
                name: "Main Header Release",
            }),
        ).toBeInTheDocument();
        expect(
            screen.getByRole("heading", { name: "Alternate Header Release" }),
        ).toBeInTheDocument();
        expect(supabaseMocks.from).toHaveBeenCalledOnce();
        expect(supabaseMocks.from).toHaveBeenCalledWith("user_headers");
        expect(supabaseMocks.assignmentsSelect).toHaveBeenCalledWith(
            "headers(id,github_cache)",
        );
        // The GitHub API must not be called from the browser.
        expect(supabaseMocks.fetch).not.toHaveBeenCalled();

        const downloadButtons = screen.getAllByRole("button", {
            name: "Download",
        });
        expect(downloadButtons).toHaveLength(2);
        expect(downloadButtons[0]).toHaveAttribute(
            "href",
            "https://github.com/example/alternate/releases/download/v2.0.0/alternate-2.0.0.zip",
        );
        expect(downloadButtons[1]).toHaveAttribute(
            "href",
            "https://github.com/example/main-header/releases/download/v1.2.0/main-header-1.2.0.zip",
        );

        await user.click(
            screen.getByRole("button", {
                name: "Release details: Main Header Release",
            }),
        );
        const dialog = screen.getByRole("dialog");
        // The notes are Markdown: the bullet renders as a list item.
        expect(
            (await within(dialog).findByText("updates the main header"))
                .tagName,
        ).toBe("LI");
        expect(within(dialog).getByText("Fixes")).toBeInTheDocument();
        expect(within(dialog).getByText("v1.2.0")).toBeInTheDocument();
        // Size of the library zip sits under the release date; the file
        // name and type are not shown.
        expect(within(dialog).getByText("Size").nextElementSibling).toHaveTextContent(
            "2 KB",
        );
        expect(within(dialog).queryByText("main-header-1.2.0.zip")).toBeNull();
        expect(within(dialog).queryByText(/application\/zip/)).toBeNull();
        expect(dialog.querySelector("time")).toHaveAttribute(
            "datetime",
            "2025-03-01T10:00:00Z",
        );
        // The popup only lists the files; downloading happens from the card.
        expect(within(dialog).queryByRole("link")).not.toBeInTheDocument();
        expect(
            within(dialog).queryByRole("button", { name: "Download" }),
        ).not.toBeInTheDocument();
    });

    it("renders release notes as Markdown", async () => {
        supabaseMocks.assignmentsSelect.mockResolvedValue({
            data: [
                assignment("header-1", {
                    body: "## Changes\n\nThis is **important** and `code`.\n\nSee [the docs](https://example.com/docs).\n\n| Name | Value |\n| ---- | ----- |\n| a | 1 |",
                }),
            ],
            error: null,
        });
        renderHome();

        const { dialog } = await openDetails("Main Header Release");

        expect(
            await within(dialog).findByRole("heading", { name: "Changes" }),
        ).toBeInTheDocument();
        expect(within(dialog).getByText("important").tagName).toBe("STRONG");
        expect(within(dialog).getByText("code").tagName).toBe("CODE");
        expect(
            within(dialog).getByRole("table"),
        ).toBeInTheDocument();
        expect(
            within(dialog).getByRole("link", { name: "the docs" }),
        ).toHaveAttribute("href", "https://example.com/docs");
        expect(
            within(dialog).getByRole("link", { name: "the docs" }),
        ).toHaveAttribute("target", "_blank");
        expect(
            within(dialog).getByRole("link", { name: "the docs" }),
        ).toHaveAttribute("rel", "noopener noreferrer");
    });

    it("does not render raw HTML, images or unsafe links from release notes", async () => {
        supabaseMocks.assignmentsSelect.mockResolvedValue({
            data: [
                assignment("header-1", {
                    body: "Safe text\n\n<script>window.hacked = true</script>\n\n<img src=x onerror=alert(1)>\n\n![tracker](https://evil.example/pixel.png)\n\n[click](javascript:alert(1))",
                }),
            ],
            error: null,
        });
        renderHome();

        const { dialog } = await openDetails("Main Header Release");

        await within(dialog).findByText("Safe text");
        expect(dialog.querySelector("script")).toBeNull();
        expect(dialog.querySelector("img")).toBeNull();
        expect(
            (window as unknown as { hacked?: boolean }).hacked,
        ).toBeUndefined();
        const link = within(dialog).queryByRole("link", { name: "click" });
        expect(link?.getAttribute("href") ?? "").not.toMatch(/^javascript:/i);
    });

    it("shows a clean description without generated release metadata", async () => {
        supabaseMocks.assignmentsSelect.mockResolvedValue({
            data: [
                assignment("header-1", {
                    body: "A concise header description.\n\n---\n\nCommit: 292ca1c6abad3100a496a9976195d9900a945794\n\nIncluded headers:\n- `hardware/slaves/default/rt-radio-default.h`",
                }),
            ],
            error: null,
        });
        renderHome();

        const { dialog } = await openDetails("Main Header Release");

        expect(
            await within(dialog).findByText("A concise header description."),
        ).toBeInTheDocument();
        expect(within(dialog).queryByText(/Commit:|Included headers:/)).toBeNull();
    });

    it("does not show headers the user cannot read", async () => {
        supabaseMocks.assignmentsSelect.mockResolvedValue({
            data: [{ headers: null }, assignment("header-1")],
            error: null,
        });
        renderHome();

        expect(
            await screen.findByRole("heading", {
                name: "Main Header Release",
            }),
        ).toBeInTheDocument();
        expect(screen.getAllByRole("button", { name: "Download" })).toHaveLength(
            1,
        );
    });

    it("offers no download for a release without a library zip", async () => {
        supabaseMocks.assignmentsSelect.mockResolvedValue({
            data: [assignment("header-1", { assets: [] })],
            error: null,
        });
        renderHome();

        expect(
            await screen.findByRole("heading", {
                name: "Main Header Release",
            }),
        ).toBeInTheDocument();
        expect(
            screen.queryByRole("button", { name: "Download" }),
        ).not.toBeInTheDocument();
    });

    it("shows the empty state when the user has no assignments", async () => {
        supabaseMocks.assignmentsSelect.mockResolvedValue({
            data: [],
            error: null,
        });
        renderHome();

        expect(
            await screen.findByText(
                "No downloadable headers are assigned to your account yet. Ask an administrator to add them to your user_headers list.",
            ),
        ).toBeInTheDocument();
        expect(supabaseMocks.from).toHaveBeenCalledOnce();
    });

    it("treats a missing response as an empty list", async () => {
        supabaseMocks.assignmentsSelect.mockResolvedValue({
            data: null,
            error: null,
        });
        renderHome();

        expect(
            await screen.findByText(
                "No downloadable headers are assigned to your account yet. Ask an administrator to add them to your user_headers list.",
            ),
        ).toBeInTheDocument();
    });

    it("shows a clear error state when the headers cannot be loaded", async () => {
        const consoleError = vi
            .spyOn(console, "error")
            .mockImplementation(() => {});
        const loadError = {
            code: "PGRST116",
            message: "Database unavailable",
        };
        supabaseMocks.assignmentsSelect.mockResolvedValue({
            data: null,
            error: loadError,
        });
        renderHome();

        expect(await screen.findByRole("alert")).toHaveTextContent(
            "We couldn't load your files. If the issue persists, contact the site administrator.",
        );
        expect(consoleError).toHaveBeenCalledWith(
            "[RT-Radio] Loading assigned header releases failed",
            loadError,
        );
    });

    it("shows an error when an assigned header has no cached release yet", async () => {
        const consoleError = vi
            .spyOn(console, "error")
            .mockImplementation(() => {});
        supabaseMocks.assignmentsSelect.mockResolvedValue({
            data: [{ headers: { id: "header-1", github_cache: null } }],
            error: null,
        });
        renderHome();

        expect(await screen.findByRole("alert")).toHaveTextContent(
            "We couldn't load your files.",
        );
        expect(consoleError).toHaveBeenCalledWith(
            "[RT-Radio] Loading assigned header releases failed",
            new Error("Assigned header header-1 has no cached release."),
        );
    });

    it("reports invalid header rows", async () => {
        const consoleError = vi
            .spyOn(console, "error")
            .mockImplementation(() => {});
        supabaseMocks.assignmentsSelect.mockResolvedValue({
            data: [{ headers: { id: 7, github_cache: release() } }],
            error: null,
        });
        renderHome();

        expect(await screen.findByRole("alert")).toHaveTextContent(
            "We couldn't load your files.",
        );
        expect(consoleError).toHaveBeenCalledWith(
            "[RT-Radio] Loading assigned header releases failed",
            new Error("Assigned header has an invalid format."),
        );
    });

    it("reports cached releases with invalid metadata", async () => {
        const consoleError = vi
            .spyOn(console, "error")
            .mockImplementation(() => {});
        supabaseMocks.assignmentsSelect.mockResolvedValue({
            data: [
                { headers: { id: "header-1", github_cache: { tag_name: 5 } } },
            ],
            error: null,
        });
        renderHome();

        expect(await screen.findByRole("alert")).toHaveTextContent(
            "We couldn't load your files.",
        );
        expect(consoleError).toHaveBeenCalledWith(
            "[RT-Radio] Loading assigned header releases failed",
            new Error("Cached release has invalid release metadata."),
        );
    });

    it("shows fallbacks when descriptions, dates, and assets are unavailable", async () => {
        supabaseMocks.assignmentsSelect.mockResolvedValue({
            data: [
                assignment("header-1", {
                    name: "Bare Header Release",
                    body: "   ",
                    published_at: "not-a-date",
                    assets: [],
                }),
            ],
            error: null,
        });
        renderHome();

        const { user, dialog } = await openDetails("Bare Header Release");

        expect(within(dialog).getByText("No description was provided."))
            .toBeInTheDocument();
        expect(within(dialog).queryByText("Size")).toBeNull();
        expect(dialog.querySelector("time")).toBeNull();

        await user.click(within(dialog).getByRole("button", { name: "Close" }));
        await waitFor(() =>
            expect(screen.queryByRole("dialog")).not.toBeInTheDocument(),
        );
    });
});
