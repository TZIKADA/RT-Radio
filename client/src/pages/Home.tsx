import { lazy, Suspense, useEffect, useMemo, useState } from "react";
import { Button, Card, Col, Container, Modal, Row } from "react-bootstrap";
import AppControls from "../components/AppControls";
import AdminErrorAlert from "../components/AdminErrorAlert";
import { useTranslation } from "../components/LanguageProvider";
import { parseGitHubRelease, type GitHubRelease } from "../lib/github-releases";
import { logAppError } from "../lib/errors";
import { supabase } from "../lib/supabase";

// The Markdown renderer is only needed once a release dialog is opened, so it
// is split out of the main bundle to keep the first load fast.
const ReleaseNotes = lazy(() => import("../components/ReleaseNotes"));

// Release metadata is cached in `headers.github_cache` (refreshed by the
// release workflows), so the client never has to call the rate-limited
// GitHub API.
type AssignedHeader = {
    id: string;
    release: GitHubRelease;
};

function parseHeaderRecord(value: unknown): AssignedHeader {
    if (
        typeof value !== "object" ||
        value === null ||
        !("id" in value) ||
        typeof value.id !== "string" ||
        !("github_cache" in value)
    ) {
        throw new Error("Assigned header has an invalid format.");
    }
    if (value.github_cache === null) {
        throw new Error(`Assigned header ${value.id} has no cached release.`);
    }

    return { id: value.id, release: parseGitHubRelease(value.github_cache) };
}

// An assignment embeds its header as one object (many-to-one). A header the
// user cannot read comes back as null and is skipped.
function embeddedHeaders(assignment: unknown): unknown[] {
    if (typeof assignment !== "object" || assignment === null) return [];
    const embedded = (assignment as { headers?: unknown }).headers;
    if (Array.isArray(embedded)) return embedded;
    return embedded ? [embedded] : [];
}

function formatFileSize(size: number, language: string) {
    const units = ["B", "KB", "MB", "GB", "TB"];
    let value = size;
    let unitIndex = 0;

    while (value >= 1024 && unitIndex < units.length - 1) {
        value /= 1024;
        unitIndex += 1;
    }

    return `${new Intl.NumberFormat(language, {
        maximumFractionDigits: 1,
    }).format(value)} ${units[unitIndex]}`;
}

function formatReleaseDate(date: string | null, language: string) {
    if (!date) return null;

    const parsedDate = new Date(date);
    if (Number.isNaN(parsedDate.getTime())) return null;

    return new Intl.DateTimeFormat(language, { dateStyle: "medium" }).format(
        parsedDate,
    );
}

export default function Home() {
    const { language, t } = useTranslation();
    const [headers, setHeaders] = useState<AssignedHeader[]>([]);
    const [loading, setLoading] = useState(true);
    const [error, setError] = useState(false);
    const [selectedHeader, setSelectedHeader] =
        useState<AssignedHeader | null>(null);

    const sortedHeaders = useMemo(
        () =>
            [...headers].sort((left, right) =>
                left.release.title.localeCompare(
                    right.release.title,
                    language,
                ),
            ),
        [headers, language],
    );

    useEffect(() => {
        let active = true;

        async function loadHeaders() {
            setLoading(true);
            setError(false);
            setHeaders([]);

            try {
                // One round trip: each assignment embeds its header row
                // (user_headers.header_id -> headers.id).
                const { data: assignments, error: assignmentsError } =
                    await supabase
                        .from("user_headers")
                        .select("headers(id,github_cache)");

                if (assignmentsError) throw assignmentsError;

                const assignedHeaders = ((assignments ?? []) as unknown[])
                    .flatMap(embeddedHeaders)
                    .map(parseHeaderRecord);

                if (active) setHeaders(assignedHeaders);
            } catch (loadError) {
                logAppError(
                    "Loading assigned header releases failed",
                    loadError,
                );
                if (active) setError(true);
            } finally {
                if (active) setLoading(false);
            }
        }

        void loadHeaders();
        return () => {
            active = false;
        };
    }, []);

    const releaseDate = selectedHeader
        ? formatReleaseDate(selectedHeader.release.publishedAt, language)
        : null;

    return (
        <Container className="py-5 min-vh-100 d-flex flex-column">
            <AppControls />

            <main className="my-auto pt-5">
                <h1 className="visually-hidden">{t("yourHeaders")}</h1>

                {error && <AdminErrorAlert message={t("headersLoadFailed")} />}
                {loading && <p className="text-muted">{t("loadingHeaders")}</p>}
                {!loading && !error && sortedHeaders.length === 0 && (
                    <p className="text-muted">{t("noHeadersAssigned")}</p>
                )}

                {!loading && !error && sortedHeaders.length > 0 && (
                    <Card className="shadow-sm">
                        <Card.Body className="p-4">
                            <Row xs={1} sm={2} md={3} xl={4} className="g-4">
                                {sortedHeaders.map((header) => (
                                    <Col key={header.id}>
                                        <Card className="h-100">
                                            <Card.Body className="d-flex flex-column gap-3 p-3">
                                                <Card.Title
                                                    as="h2"
                                                    className="h5 mb-0 text-break"
                                                >
                                                    {header.release.title}
                                                </Card.Title>
                                                <div className="mt-auto d-grid gap-2">
                                                    <Button
                                                        variant="outline-secondary"
                                                        className="d-flex align-items-center justify-content-center gap-2"
                                                        aria-label={`${t("releaseInfo")}: ${header.release.title}`}
                                                        onClick={() =>
                                                            setSelectedHeader(
                                                                header,
                                                            )
                                                        }
                                                    >
                                                        <i
                                                            className="bi bi-info-circle"
                                                            aria-hidden="true"
                                                        />
                                                        <span aria-hidden="true">
                                                            {t("releaseInfo")}
                                                        </span>
                                                    </Button>
                                                    <Button
                                                        as="a"
                                                        href={
                                                            header.release
                                                                .zipballUrl
                                                        }
                                                        target="_blank"
                                                        rel="noopener noreferrer"
                                                    >
                                                        {t("download")}
                                                    </Button>
                                                </div>
                                            </Card.Body>
                                        </Card>
                                    </Col>
                                ))}
                            </Row>
                        </Card.Body>
                    </Card>
                )}
            </main>

            <Modal
                show={selectedHeader !== null}
                onHide={() => setSelectedHeader(null)}
                centered
                size="lg"
            >
                {selectedHeader && (
                    <>
                        <Modal.Header closeButton dir="ltr">
                            <Modal.Title>
                                {selectedHeader.release.title}
                            </Modal.Title>
                        </Modal.Header>
                        <Modal.Body>
                            <dl className="release-details mb-4">
                                <dt>{t("releaseTag")}</dt>
                                <dd>
                                    <code dir="ltr">
                                        {selectedHeader.release.tag}
                                    </code>
                                </dd>
                                {releaseDate && (
                                    <>
                                        <dt>{t("releaseDate")}</dt>
                                        <dd>
                                            <time
                                                dateTime={
                                                    selectedHeader.release
                                                        .publishedAt ?? undefined
                                                }
                                            >
                                                {releaseDate}
                                            </time>
                                        </dd>
                                    </>
                                )}
                            </dl>

                            <h3 className="h6 fw-bold">{t("description")}</h3>
                            <div className="mb-4">
                                {selectedHeader.release.description ? (
                                    <Suspense
                                        fallback={
                                            <div
                                                className="release-description release-description-plain"
                                                dir="auto"
                                            >
                                                {
                                                    selectedHeader.release
                                                        .description
                                                }
                                            </div>
                                        }
                                    >
                                        <ReleaseNotes>
                                            {selectedHeader.release.description}
                                        </ReleaseNotes>
                                    </Suspense>
                                ) : (
                                    <div
                                        className="release-description"
                                        dir="auto"
                                    >
                                        {t("noReleaseDescription")}
                                    </div>
                                )}
                            </div>

                            <h3 className="h6 fw-bold">{t("releaseFiles")}</h3>
                            {selectedHeader.release.assets.length > 0 ? (
                                <ul className="list-unstyled mb-0">
                                    {selectedHeader.release.assets.map(
                                        (asset) => (
                                            <li
                                                key={asset.downloadUrl}
                                                className="d-flex flex-wrap justify-content-between align-items-center gap-2 py-2 border-bottom"
                                            >
                                                <span dir="ltr">
                                                    <span className="fw-semibold">
                                                        {asset.name}
                                                    </span>
                                                    <small className="d-block text-muted">
                                                        {formatFileSize(
                                                            asset.size,
                                                            language,
                                                        )}
                                                        {asset.contentType &&
                                                            ` · ${asset.contentType}`}
                                                    </small>
                                                </span>
                                                <a
                                                    href={asset.downloadUrl}
                                                    target="_blank"
                                                    rel="noopener noreferrer"
                                                >
                                                    {t("downloadAsset")}
                                                </a>
                                            </li>
                                        ),
                                    )}
                                </ul>
                            ) : (
                                <p className="text-muted mb-0">
                                    {t("noReleaseAssets")}
                                </p>
                            )}
                        </Modal.Body>
                    </>
                )}
            </Modal>
        </Container>
    );
}
