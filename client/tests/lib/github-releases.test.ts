import { describe, expect, it } from "vitest";
import { parseGitHubRelease } from "../../src/lib/github-releases";

const releasePayload = {
    name: "Header v1",
    tag_name: "v1.0.0",
    body: "First release",
    published_at: "2025-03-01T10:00:00Z",
    zipball_url: "https://api.github.com/repos/example/header/zipball/v1.0.0",
    assets: [
        {
            name: "header.bin",
            size: 128,
            content_type: "application/octet-stream",
            browser_download_url:
                "https://github.com/example/header/releases/download/v1.0.0/header.bin",
        },
    ],
};

describe("parseGitHubRelease", () => {
    it("parses release details and asset metadata from a cached release", () => {
        expect(parseGitHubRelease(releasePayload)).toEqual({
            title: "Header v1",
            description: "First release",
            tag: "v1.0.0",
            publishedAt: "2025-03-01T10:00:00Z",
            zipballUrl:
                "https://api.github.com/repos/example/header/zipball/v1.0.0",
            assets: [
                {
                    name: "header.bin",
                    size: 128,
                    contentType: "application/octet-stream",
                    downloadUrl:
                        "https://github.com/example/header/releases/download/v1.0.0/header.bin",
                },
            ],
        });
    });

    it("uses the tag as title and handles releases without optional details", () => {
        expect(
            parseGitHubRelease({
                ...releasePayload,
                name: " ",
                body: null,
                published_at: null,
                assets: [
                    {
                        name: "empty.bin",
                        size: 0,
                        content_type: null,
                        browser_download_url:
                            "https://codeload.github.com/example/header/empty.bin",
                    },
                ],
            }),
        ).toMatchObject({
            title: "v1.0.0",
            description: null,
            publishedAt: null,
            assets: [{ contentType: null, size: 0 }],
        });
    });

    it("removes generated release metadata while preserving the description", () => {
        expect(
            parseGitHubRelease({
                ...releasePayload,
                body: "A useful description.\n\n---\n\nCommit: 292ca1c6abad3100a496a9976195d9900a945794\n\nIncluded headers:\n- `hardware/slaves/default/rt-radio-default.h`",
            }),
        ).toMatchObject({ description: "A useful description." });
    });

    it("returns null for release notes containing only generated metadata", () => {
        expect(
            parseGitHubRelease({
                ...releasePayload,
                body: "\n\n---\n\nCommit: 292ca1c6abad3100a496a9976195d9900a945794\n\nIncluded headers:\n- `hardware/slaves/default/rt-radio-default.h`",
            }),
        ).toMatchObject({ description: null });
    });

    it("rejects malformed release metadata", () => {
        expect(() => parseGitHubRelease(null)).toThrow(
            "Cached release has invalid release metadata.",
        );
        expect(() =>
            parseGitHubRelease({ ...releasePayload, assets: "nope" }),
        ).toThrow("Cached release has invalid release metadata.");
        expect(() =>
            parseGitHubRelease({
                ...releasePayload,
                assets: [{ ...releasePayload.assets[0], size: -1 }],
            }),
        ).toThrow("GitHub release contains invalid asset metadata.");
        expect(() =>
            parseGitHubRelease({
                ...releasePayload,
                assets: [{ ...releasePayload.assets[0], content_type: 42 }],
            }),
        ).toThrow("GitHub release contains invalid asset metadata.");
    });

    it("rejects untrusted asset and archive download URLs", () => {
        expect(() =>
            parseGitHubRelease({
                ...releasePayload,
                assets: [
                    {
                        ...releasePayload.assets[0],
                        browser_download_url:
                            "http://github.com/example/header/download",
                    },
                ],
            }),
        ).toThrow("GitHub release contains an invalid asset download URL.");

        expect(() =>
            parseGitHubRelease({
                ...releasePayload,
                assets: [
                    {
                        ...releasePayload.assets[0],
                        browser_download_url: null,
                    },
                ],
            }),
        ).toThrow("GitHub release is missing asset download URL.");

        expect(() =>
            parseGitHubRelease({
                ...releasePayload,
                zipball_url: "https://example.com/archive.zip",
            }),
        ).toThrow("GitHub release contains an invalid source archive URL.");
    });
});
