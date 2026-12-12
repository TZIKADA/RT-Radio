import { Alert, Card, Container } from "react-bootstrap";
import AppControls from "../components/AppControls";

function ScreenshotPlaceholder({
    title,
    description,
}: {
    title: string;
    description: string;
}) {
    return (
        <div
            className="guide-screenshot-placeholder"
            role="img"
            aria-label={`Screenshot placeholder: ${title}`}
        >
            <i className="bi bi-image" aria-hidden="true" />
            <strong>{title}</strong>
            <span>{description}</span>
        </div>
    );
}

function CodeBlock({ children }: { children: string }) {
    return (
        <pre className="guide-code-block">
            <code>{children}</code>
        </pre>
    );
}

export default function Guide() {
    return (
        <Container className="py-5" style={{ maxWidth: "48rem" }}>
            <AppControls />

            <main className="pt-3" dir="ltr">
                <h1 className="h2 mb-2">Install a header library</h1>
                <p className="text-body-secondary mb-4">
                    A header ZIP is an Arduino library. Install it in the IDE,
                    or add its extracted folder to a PlatformIO project.
                </p>

                <Alert variant="info" className="mb-4">
                    <strong className="guide-note-title">Before you start:</strong>{" "}
                    Download the ZIP from your RT-Radio account. For Arduino IDE,
                    keep the ZIP compressed. For PlatformIO, extract it first.
                </Alert>

                <Card className="shadow-sm mb-3">
                    <Card.Body className="p-4">
                        <Card.Title as="h2" className="h5 mb-3">
                            Arduino IDE
                        </Card.Title>
                        <p className="text-body-secondary">
                            Use the IDE's ZIP-library installer. You do not
                            need to copy files into your sketch manually.
                        </p>

                        <ol className="guide-steps">
                            <li className="guide-step">
                                <div className="guide-step-content">
                                    <strong>Download your header ZIP.</strong>
                                    <div>
                                        Open the RT-Radio <strong>Downloads</strong>
                                        page and download the header assigned to
                                        your account.
                                    </div>
                                </div>
                            </li>
                            <li className="guide-step">
                                <div className="guide-step-content">
                                    <strong>Open the ZIP-library command.</strong>
                                    <div>
                                        In Arduino IDE, choose{" "}
                                        <strong>Sketch → Include Library → Add .ZIP Library…</strong>.
                                    </div>
                                    <ScreenshotPlaceholder
                                        title="Arduino IDE library menu"
                                        description="Screenshot placeholder: show Sketch open, Include Library highlighted, and Add .ZIP Library… selected."
                                    />
                                </div>
                            </li>
                            <li className="guide-step">
                                <div className="guide-step-content">
                                    <strong>Select the downloaded ZIP.</strong>
                                    <div>
                                        Browse to the ZIP file and open it. The
                                        IDE installs the library into your
                                        sketchbook's libraries folder.
                                    </div>
                                    <ScreenshotPlaceholder
                                        title="Choose the header ZIP"
                                        description="Screenshot placeholder: show the downloaded header ZIP selected in the file picker."
                                    />
                                </div>
                            </li>
                            <li className="guide-step">
                                <div className="guide-step-content">
                                    <strong>Include the header in your sketch.</strong>
                                    <div>
                                        Add the header include near the top of
                                        your <code>.ino</code> file:
                                    </div>
                                    <CodeBlock>
                                        {"#include <rtr-default.h>\n\nvoid setup() {}\nvoid loop() {}"}
                                    </CodeBlock>
                                    <div className="small text-body-secondary mt-2">
                                        Select an ESP32 board under{" "}
                                        <strong>Tools → Board</strong> before
                                        compiling; the library targets ESP32.
                                    </div>
                                </div>
                            </li>
                        </ol>
                    </Card.Body>
                </Card>

                <Card className="shadow-sm mb-3">
                    <Card.Body className="p-4">
                        <Card.Title as="h2" className="h5 mb-3">
                            PlatformIO
                        </Card.Title>
                        <p className="text-body-secondary">
                            PlatformIO discovers project libraries from the
                            project's <code>lib/</code> directory. Copy the
                            library folder there and keep its internal
                            structure intact.
                        </p>

                        <ol className="guide-steps">
                            <li className="guide-step">
                                <div className="guide-step-content">
                                    <strong>Extract the downloaded ZIP.</strong>
                                    <div>
                                        The archive contains one library folder,
                                        for example <code>rtr-default/</code>.
                                    </div>
                                </div>
                            </li>
                            <li className="guide-step">
                                <div className="guide-step-content">
                                    <strong>Copy the folder into your project.</strong>
                                    <div>
                                        Put the entire extracted library folder
                                        inside your PlatformIO project's{" "}
                                        <code>lib/</code> directory. Do not copy
                                        only the header file.
                                    </div>
                                    <CodeBlock>
                                        {"my-project/\n├── platformio.ini\n├── lib/\n│   └── rtr-default/\n│       ├── library.properties\n│       └── src/\n│           ├── rtr-default.cpp\n│           └── rtr-default.h\n└── src/\n    └── main.cpp"}
                                    </CodeBlock>
                                    <ScreenshotPlaceholder
                                        title="PlatformIO project structure"
                                        description="Screenshot placeholder: show the library folder under the project's lib directory, with library.properties and both source files visible."
                                    />
                                </div>
                            </li>
                            <li className="guide-step">
                                <div className="guide-step-content">
                                    <strong>Include the header in your source file.</strong>
                                    <div>
                                        In <code>src/main.cpp</code>, include
                                        the header and keep your project set to
                                        the Arduino framework on an ESP32 target:
                                    </div>
                                    <CodeBlock>
                                        {"#include <Arduino.h>\n#include <rtr-default.h>\n\nvoid setup() {}\nvoid loop() {}"}
                                    </CodeBlock>
                                </div>
                            </li>
                            <li className="guide-step">
                                <div className="guide-step-content">
                                    <strong>Build the project.</strong>
                                    <div>
                                        Build from PlatformIO. The library is
                                        discovered automatically from{" "}
                                        <code>lib/rtr-default/</code>.
                                    </div>
                                </div>
                            </li>
                        </ol>
                    </Card.Body>
                </Card>

                <Card className="shadow-sm">
                    <Card.Body className="p-4">
                        <Card.Title as="h2" className="h5 mb-3">
                            Troubleshooting
                        </Card.Title>
                        <h3 className="h6">Header file not found</h3>
                        <p>
                            Check that the library was installed or copied as
                            described above, and that the include name matches
                            the actual header filename (for example,
                            <code>rtr-default.h</code>).
                        </p>
                        <h3 className="h6">The library is not detected in PlatformIO</h3>
                        <p className="mb-0">
                            Make sure the folder containing{" "}
                            <code>library.properties</code> is directly inside
                            the project's <code>lib/</code> directory, and that
                            its <code>src/</code> subdirectory contains the
                            <code>.h</code> and <code>.cpp</code> files.
                        </p>
                    </Card.Body>
                </Card>
            </main>
        </Container>
    );
}
