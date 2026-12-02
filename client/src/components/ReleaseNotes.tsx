import Markdown from "react-markdown";
import remarkGfm from "remark-gfm";

// Release notes come from a folder's README, so they are rendered as
// Markdown. react-markdown never emits raw HTML (it is shown as text) and
// strips unsafe link protocols such as `javascript:`.
export default function ReleaseNotes({ children }: { children: string }) {
    return (
        <div className="release-description" dir="auto">
            <Markdown
                remarkPlugins={[remarkGfm]}
                // README images are usually repo-relative (they would be
                // broken here) or hosted elsewhere (they would leak visits).
                disallowedElements={["img"]}
                components={{
                    a: ({ node: _node, ...props }) => (
                        <a
                            {...props}
                            target="_blank"
                            rel="noopener noreferrer"
                        />
                    ),
                    table: ({ node: _node, ...props }) => (
                        <table {...props} className="table table-sm" />
                    ),
                }}
            >
                {children}
            </Markdown>
        </div>
    );
}
