# shellcheck shell=bash
# Developer ID signing and notarization for scripts/package.sh, which sources this file.
#
# A release is signed with a Developer ID and notarized, so that macOS opens the installer and
# loads the zip's bundles as downloaded, with no Open Anyway and no Terminal step. Three inputs
# turn it on, all or none:
#
#   SIGN_APP_IDENTITY        "Developer ID Application: <name> (<team ID>)", signs the bundles
#   SIGN_INSTALLER_IDENTITY  "Developer ID Installer: <name> (<team ID>)", signs the installer
#   NOTARY_PROFILE           a notarytool keychain profile (xcrun notarytool store-credentials),
#                            in NOTARY_KEYCHAIN if that is set, else in the default keychain
#
# Without them the bundles are signed ad hoc, as a pull request's dry run and local builds are.
# REQUIRE_DEVELOPER_ID=1 (the release workflow, on a tag or with the apple-signing environment)
# refuses to fall back to ad hoc. Written for the bash 3.2 macOS ships.

# Prints developer-id or ad-hoc, or fails when a release would not be signed: an input set
# without the others, none with REQUIRE_DEVELOPER_ID=1, or an identity the keychain lacks.
signing_mode() {
    local name given="" missing=""
    for name in SIGN_APP_IDENTITY SIGN_INSTALLER_IDENTITY NOTARY_PROFILE; do
        # "Set" means not empty: GitHub passes a variable it does not have as an empty string.
        if [[ -n "${!name:-}" ]]; then
            given+=" $name"
        else
            missing+=" $name"
        fi
    done
    if [[ -z "$given" ]]; then
        if [[ "${REQUIRE_DEVELOPER_ID:-}" == 1 ]]; then
            echo "A release must be signed with a Developer ID: set$missing" >&2
            return 1
        fi
        echo ad-hoc
        return 0
    fi
    if [[ -n "$missing" ]]; then
        echo "Developer ID signing needs$missing as well as$given" >&2
        return 1
    fi
    # Without -p codesigning, which would leave out the installer identity.
    local identities
    identities="$(security find-identity -v)"
    for name in SIGN_APP_IDENTITY SIGN_INSTALLER_IDENTITY; do
        if ! grep -qF "\"${!name}\"" <<<"$identities"; then
            echo "The keychain has no valid identity \"${!name}\" ($name)" >&2
            return 1
        fi
    done
    echo developer-id
}

# The team ID in an identity's name: "Developer ID Application: Name (ABCDE12345)" → ABCDE12345.
identity_team() {
    local team="${1##*(}"
    echo "${team%)}"
}

# Signs a bundle and checks the signature. Developer ID: the hardened runtime, which changes nothing
# in a host (a plug-in runs with its host's), and a secure timestamp, without which the signature
# would stop being trusted when the certificate expires. No --deep and no entitlements: each bundle
# holds one Mach-O, and entitlements on library code do nothing useful.
sign_bundle() {
    local mode="$1" bundle="$2"
    if [[ "$mode" != developer-id ]]; then
        codesign --force --sign - "$bundle"
        codesign --verify --strict "$bundle"
        return 0
    fi
    codesign --force --options runtime --timestamp --sign "$SIGN_APP_IDENTITY" "$bundle"
    codesign --verify --strict "$bundle"
    local details
    details="$(codesign -dvv "$bundle" 2>&1)"
    if ! grep -qx 'Authority=Developer ID Application: .*' <<<"$details"; then
        echo "$bundle is not signed by a Developer ID Application identity" >&2
        return 1
    fi
    if ! grep -qxF "TeamIdentifier=$(identity_team "$SIGN_APP_IDENTITY")" <<<"$details"; then
        echo "$bundle is signed by another team than $SIGN_APP_IDENTITY's" >&2
        return 1
    fi
    if ! grep -q '^Timestamp=' <<<"$details"; then
        echo "$bundle has no secure timestamp" >&2
        return 1
    fi
}

# Submits a file to Apple's notary service and waits for its answer. Prints the notarization log
# whatever the answer, as Apple asks, and fails unless the submission was Accepted. The 30 minutes
# bound only the wait, which takes minutes when the service is well; past them the run fails
# rather than waiting out GitHub's six-hour job limit, and Apple goes on processing.
notarize() {
    local file="$1" result id status
    if [[ -n "${NOTARY_KEYCHAIN:-}" ]]; then
        set -- --keychain-profile "$NOTARY_PROFILE" --keychain "$NOTARY_KEYCHAIN"
    else
        set -- --keychain-profile "$NOTARY_PROFILE"
    fi
    # notarytool's exit status does not say whether the submission was accepted; its answer does.
    result="$(xcrun notarytool submit "$file" "$@" --wait --timeout 30m --output-format json)" ||
        true
    id="$(sed -n 's/.*"id" *: *"\([^"]*\)".*/\1/p' <<<"$result")"
    status="$(sed -n 's/.*"status" *: *"\([^"]*\)".*/\1/p' <<<"$result")"
    if [[ -z "$id" ]]; then
        echo "$file: the notary service did not take the submission: $result" >&2
        return 1
    fi
    echo "Notarization of $file ($id): ${status:-no status}"
    xcrun notarytool log "$id" "$@" || echo "The notarization log of $id could not be read" >&2
    if [[ "$status" != Accepted ]]; then
        echo "$file was not notarized: ${status:-no status}" >&2
        return 1
    fi
}
