import { Routes, Route, useLocation } from "react-router";
import { Container } from "react-bootstrap";
import RequireAuth from "./auth/RequireAuth";
import AdminErrorAlert from "./components/AdminErrorAlert";
import Login from "./pages/Login";
import ForgotPassword from "./pages/ForgotPassword";
import ResetPassword from "./pages/ResetPassword";
import SignUp from "./pages/SignUp";
import Home from "./pages/Home";
import Account from "./pages/Account";
import Devices from "./pages/Devices";
import Contact from "./pages/Contact";
import Guide from "./pages/Guide";
import { LanguageProvider, useTranslation } from "./components/LanguageProvider";
import { useAuth } from "./auth/useAuth";

function AppRoutes() {
    const { authError } = useAuth();
    const { t } = useTranslation();
    const location = useLocation();

    if (authError && !["/contact", "/guide"].includes(location.pathname)) {
        return (
            <Container className="py-5">
                <AdminErrorAlert message={t("requestFailed")} />
            </Container>
        );
    }

    return (
        <Routes>
            <Route path="/login" element={<Login />} />
            <Route path="/forgot-password" element={<ForgotPassword />} />
            <Route path="/reset-password" element={<ResetPassword />} />
            <Route path="/sign-up" element={<SignUp />} />
            <Route path="/contact" element={<Contact />} />
            <Route path="/guide" element={<Guide />} />

            <Route element={<RequireAuth />}>
                <Route path="/" element={<Home />} />
                <Route path="/devices" element={<Devices />} />
                <Route path="/account" element={<Account />} />
            </Route>
        </Routes>
    );
}

export default function App() {
    return (
        <LanguageProvider>
            <AppRoutes />
        </LanguageProvider>
    );
}
