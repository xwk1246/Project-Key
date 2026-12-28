"""HTTPS-only downloads for the standalone build and corpus scripts."""
from urllib.parse import urlsplit
from urllib.request import HTTPRedirectHandler, Request, build_opener


def _validate(url):
    parts = urlsplit(url)
    if parts.scheme != "https" or not parts.hostname or parts.username is not None:
        raise ValueError("Expected an HTTPS URL without credentials")


class _Redirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        _validate(newurl)
        redirected = super().redirect_request(req, fp, code, msg, headers, newurl)
        if redirected is not None and req.host != redirected.host:
            redirected.remove_header("Authorization")
        return redirected


def download(request, timeout=60):
    _validate(request.full_url if isinstance(request, Request) else request)
    return build_opener(_Redirect()).open(request, timeout=timeout)
