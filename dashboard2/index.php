<?php
// Copyright (c) 2026 Luc Engelmann (LX1IQ)
// Maintenance and further development of XLX.

function ParrotRefreshDelay($options) {
    $delay = isset($options['ParrotRefreshDelay']) ? $options['ParrotRefreshDelay'] : 0;
    if ((!is_string($delay) && !is_int($delay)) || !preg_match('/^[0-9]+$/D', (string)$delay)) return 0;
    if ((int)$delay === 0 || (int)$delay > 2147483647) return 0;
    $delay = max(2000, (int)$delay);
    if (!empty($options['PageRefreshActive']) && $delay >= (int)$options['PageRefreshDelay']) return 0;
    return $delay;
}

// Keep the status request independent of sessions, CallingHome and page rendering.
if (isset($_GET['parrot'])) {
    header('Content-Type: application/json');
    header('Cache-Control: no-store');
    header('X-Content-Type-Options: nosniff');
    if ($_SERVER['REQUEST_METHOD'] !== 'GET' || $_GET['parrot'] !== '1') {
        http_response_code(400);
        exit;
    }
    ini_set('display_errors', '0');
    ob_start();
    try {
        require_once './pgs/config.inc.php';
        if (!ParrotRefreshDelay($PageOptions)) {
            ob_end_clean();
            http_response_code(204);
            exit;
        }
        require_once './pgs/class.reflector.php';
        $state = xReflector::ReadEchoStatus($Service['XMLFile']);
    } catch (Throwable $error) {
        $state = array('status' => 'UNAVAILABLE');
    }
    ob_end_clean();
    if (!in_array($state['status'], array('AVAILABLE', 'BUSY', 'DISABLED'), true)) {
        http_response_code(503);
        $state = array('status' => 'UNKNOWN');
    }
    echo json_encode($state);
    exit;
}

// Check if we are serving HTTPS
function isHttps() {
    // Check standard HTTPS indicators
    if (!empty($_SERVER['HTTPS']) && $_SERVER['HTTPS'] !== 'off') {
        return true;
    }
    if (!empty($_SERVER['SERVER_PORT']) && $_SERVER['SERVER_PORT'] == 443) {
        return true;
    }
    // Check for proxy/load balancer headers
    if (!empty($_SERVER['HTTP_X_FORWARDED_PROTO']) && $_SERVER['HTTP_X_FORWARDED_PROTO'] === 'https') {
        return true;
    }
    if (!empty($_SERVER['HTTP_X_FORWARDED_SSL']) && $_SERVER['HTTP_X_FORWARDED_SSL'] === 'on') {
        return true;
    }
    return false;
}

session_start();

// Security headers
$isHttps = isHttps();
header("X-Frame-Options: SAMEORIGIN");
header("X-Content-Type-Options: nosniff");
header("X-XSS-Protection: 1; mode=block");
header("Referrer-Policy: strict-origin-when-cross-origin");
header("Permissions-Policy: geolocation=(), microphone=(), camera=()");

// Build CSP based on protocol
// Allow external images via both http: and https: since we can't control external links
$imgSrc = $isHttps ? "'self' data: https:" : "'self' data: http: https:";

$csp = "default-src 'self'; " .
        "script-src 'self' 'unsafe-inline'; " .
        "style-src 'self' 'unsafe-inline'; " .
        "img-src {$imgSrc}; " .
        "connect-src 'self'; " .
        "frame-ancestors 'self'";

header("Content-Security-Policy: " . $csp);

// Only add HSTS if served over HTTPS
if ($isHttps) {
        // HSTS: Force HTTPS for 1 year, but don't include subdomains (might be on local network)
        header("Strict-Transport-Security: max-age=31536000");
}

/*
 *  This dashboard is being developed by the DVBrazil Team as a courtesy to
 *  the XLX Multiprotocol Gateway Reflector Server project.
 *  The dashboard is based of the Bootstrap dashboard template. 
*/

if (file_exists("./pgs/functions.php")) {
    require_once("./pgs/functions.php");
} else {
    die("Required file not found.");
}
if (file_exists("./pgs/config.inc.php")) {
    require_once("./pgs/config.inc.php");
} else {
    die("Required file not found.");
}

if (!class_exists('ParseXML')) require_once("./pgs/class.parsexml.php");
if (!class_exists('Node')) require_once("./pgs/class.node.php");
if (!class_exists('xReflector')) require_once("./pgs/class.reflector.php");
if (!class_exists('Station')) require_once("./pgs/class.station.php");
if (!class_exists('Peer')) require_once("./pgs/class.peer.php");
if (!class_exists('Interlink')) require_once("./pgs/class.interlink.php");

// Whitelist allowed values
if (!isset($_GET['show'])) {
    $_GET['show'] = '';
}
$allowed_shows = ['users', 'repeaters', 'liveircddb', 'peers', 'reflectors',
                  'ysfpeers', 'nxdnpeers', 'p25peers', ''];
if (!in_array($_GET['show'], $allowed_shows, true)) {
    $_GET['show'] = '';
}

// Keep the node display preference local to this dashboard's existing PHP session.
$NodeVisibilityEnabled = !empty($PageOptions['NodeVisibilityToggle']);
$NodeVisibilitySessionKey = 'DashboardNodeVisibility:' . __DIR__;
$NodeVisibilityPage = $_GET['show'] === 'repeaters';
if (!$NodeVisibilityEnabled) {
    unset($_SESSION[$NodeVisibilitySessionKey]);
} elseif ($NodeVisibilityPage && isset($_POST['dashboard_node_visibility']) &&
          in_array($_POST['dashboard_node_visibility'], array('filtered', 'all'), true)) {
    $_SESSION[$NodeVisibilitySessionKey] = $_POST['dashboard_node_visibility'];
    // Avoid replaying preference submissions on refresh and start at page one.
    header('Location: ./index.php?show=repeaters', true, 303);
    exit;
}
$NodeViewAll = $NodeVisibilityEnabled && $NodeVisibilityPage &&
               ($_SESSION[$NodeVisibilitySessionKey] ?? 'filtered') === 'all';

$Reflector = new xReflector();
$Reflector->SetFlagFile("./pgs/country.csv");
$Reflector->SetPIDFile($Service['PIDFile']);
$Reflector->SetXMLFile($Service['XMLFile']);

$Reflector->LoadXML();

// Pre-parse journal data for co-located peer reflectors so the nav menu can
// display live counts.  Each page file checks isset() before re-parsing.
require_once('./pgs/parse_journal_peers.php');

// These pages need a local peer in xlxd.interlink, hide them (and skip journalctl) without one
$InterlinkFile = !empty($CallingHome['InterlinkFile']) ? $CallingHome['InterlinkFile'] : '/xlxd/xlxd.interlink';
foreach (['YSF' => 'YSFPeerPage', 'NXDN' => 'NXDNPeerPage', 'P25' => 'P25PeerPage'] as $PeerType => $PeerPage) {
    if (!empty($PageOptions[$PeerPage]['Show']) && !HasLocalPeer($PeerType, $InterlinkFile)) {
        $PageOptions[$PeerPage]['Show']        = false;
        $PageOptions[$PeerPage]['NoLocalPeer'] = true;
    }
}

$YSFPeers = [];
if (!empty($PageOptions['YSFPeerPage']['Show'])) {
    $YSFPeers = ParseJournalPeers($PageOptions['YSFPeerPage']);
}

$NXDNPeers = [];
if (!empty($PageOptions['NXDNPeerPage']['Show'])) {
    $NXDNPeers = ParseJournalPeers($PageOptions['NXDNPeerPage']);
}

$P25Peers = [];
if (!empty($PageOptions['P25PeerPage']['Show'])) {
    $P25Peers = ParseJournalPeers($PageOptions['P25PeerPage']);
}

if ($CallingHome['Active']) {

    $CallHomeNow = false;
    if (!file_exists($CallingHome['HashFile'])) {
        $Hash = CreateCode(16);
        $LastSync = 0;
        $Ressource = @fopen($CallingHome['HashFile'], "w");
        if ($Ressource) {
            @fwrite($Ressource, "<?php\n");
            @fwrite($Ressource, "\n" . '$LastSync = 0;');
            @fwrite($Ressource, "\n" . '$Hash     = "' . $Hash . '";');
            @fwrite($Ressource, "\n\n" . '?>');
            @fclose($Ressource);
            @exec("chmod 600 " . $CallingHome['HashFile']);
            $CallHomeNow = true;
        }
    } else {
        include($CallingHome['HashFile']);
        if ($LastSync < (time() - $CallingHome['PushDelay'])) {
            $Ressource = @fopen($CallingHome['HashFile'], "w");
            if ($Ressource) {
                @fwrite($Ressource, "<?php\n");
                @fwrite($Ressource, "\n" . '$LastSync = ' . time() . ';');
                @fwrite($Ressource, "\n" . '$Hash     = "' . $Hash . '";');
                @fwrite($Ressource, "\n\n" . '?>');
                @fclose($Ressource);
            }
            $CallHomeNow = true;
        }
    }

    if ($CallHomeNow || isset($_GET['callhome'])) {
        $Reflector->SetCallingHome($CallingHome, $Hash);
        $Reflector->ReadInterlinkFile();
        $Reflector->PrepareInterlinkXML();
        $Reflector->PrepareReflectorXML();
        $Reflector->CallHome();
    }
} else {
    $Hash = "";
}
?>
<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="utf-8">
    <meta http-equiv="X-UA-Compatible" content="IE=edge">
    <meta name="viewport" content="width=device-width, initial-scale=1">
    <meta name="description" content="<?php echo SafeOutputAttr($PageOptions['MetaDescription']); ?>"/>
    <meta name="keywords" content="<?php echo SafeOutputAttr($PageOptions['MetaKeywords']); ?>"/>
    <meta name="author" content="<?php echo SafeOutputAttr($PageOptions['MetaAuthor']); ?>"/>
    <meta name="revisit" content="<?php echo SafeOutputAttr($PageOptions['MetaRevisit']); ?>"/>
    <meta name="robots" content="<?php echo SafeOutputAttr($PageOptions['MetaAuthor']); ?>"/>
    <meta http-equiv="content-type" content="text/html; charset=utf-8"/>
    <title><?php echo $Reflector->GetReflectorName(); ?> Reflector Dashboard</title>
    <link rel="icon" href="./favicon.ico" type="image/vnd.microsoft.icon">
    <!-- Bootstrap core CSS -->
    <link href="css/bootstrap.min.css" rel="stylesheet">

    <!-- IE10 viewport hack for Surface/desktop Windows 8 bug -->
    <link href="css/ie10-viewport-bug-workaround.css" rel="stylesheet">

    <!-- Custom styles for this template -->
    <link href="css/dashboard.css" rel="stylesheet">

    <!-- HTML5 shim and Respond.js for IE8 support of HTML5 elements and media queries -->
    <!--[if lt IE 9]>
    <script src="https://oss.maxcdn.com/html5shiv/3.7.2/html5shiv.min.js"></script>
    <script src="https://oss.maxcdn.com/respond/1.4.2/respond.min.js"></script>
    <![endif]-->
    <?php

   $parrotDelay = ParrotRefreshDelay($PageOptions);
   $pageDelay = $PageOptions['PageRefreshActive'] && !in_array($_GET['show'], array('liveircddb', 'reflectors', 'interlinks'), true)
      ? (int)$PageOptions['PageRefreshDelay'] : 0;
   $statusView = $Reflector->GetEchoModule() !== null && in_array($_GET['show'], array('', 'users'), true);
?>
<script>
(function () {
    var pageDelay = <?php echo $pageDelay; ?>;
    var pageTimer, loading = null, away = false, editing = false;
<?php if ($statusView) { ?>
    // Keep an expiry independent of network completion, including during navigation.
    var indicator, expiry, expires = 0;
    function unknown() {
        clearTimeout(expiry);
        expires = 0;
        if (indicator) {
            indicator.textContent = "PARROT UNKNOWN";
            indicator.style.color = "gray";
        }
    }

    function armExpiry() {
        clearTimeout(expiry);
        if (!expires) return;
        var left = expires - Date.now();
        if (left <= 0) unknown();
        else expiry = setTimeout(unknown, left);
    }

    function snapshot() {
        expires = Date.now() + 30000;
        armExpiry();
    }

<?php } else { ?>
    function unknown() {}
    function armExpiry() {}
<?php } ?>
<?php if ($statusView && $parrotDelay) { ?>
    var timer, request, delay = 0, module, next = 0, retry = 0;
    // Only failed requests need to survive a document reload. Storage is optional.
    var key = "xlx.parrot:" + location.pathname.replace(/index\.php$/, "");
    function resetRetry() {
        if (retry) {
            try { sessionStorage.removeItem(key); } catch (ignore) {}
        }
        retry = 0;
    }

    function restoreRetry() {
        try {
            var saved = JSON.parse(sessionStorage.getItem(key));
            if (!saved) return;
            var now = Date.now(), limit = Math.max(delay, 30000);
            if (delay && saved.module === module && saved.delay === delay &&
                    saved.next > now - limit && saved.next <= now + limit &&
                    saved.retry >= delay && saved.retry <= limit) {
                next = Number(saved.next);
                retry = Number(saved.retry);
            } else sessionStorage.removeItem(key);
        } catch (ignore) {}
    }
    function cancelPoll() {
        clearTimeout(timer);
        var old = request;
        request = null;
        if (old) old.abort();
    }

    function schedulePoll() {
        clearTimeout(timer);
        if (delay && indicator && !request && !loading && !away && !document.hidden) {
            timer = setTimeout(poll, Math.max(0, next - Date.now()));
        }
    }

    function poll() {
        if (!delay || !indicator || request || loading || away || document.hidden) return;
        if (Date.now() < next) return schedulePoll();
        // An aborted request still consumes its interval.
        next = Date.now() + delay;
        var xhr = request = new XMLHttpRequest();
        xhr.onloadend = function () {
            if (request !== xhr) return;
            request = null;
            var state;
            try {
                if (xhr.status === 200) state = JSON.parse(xhr.responseText);
            } catch (ignore) {}
            if (xhr.status === 204 || (state && state.status === "DISABLED")) {
                // A policy change alone does not disable the service.
                if (xhr.status !== 204) {
                    clearTimeout(expiry);
                    expires = 0;
                    indicator.textContent = "";
                }
                stopPolling();
                return;
            }
            if (state && typeof state.module === "string" && /^[A-Z]$/.test(state.module) && state.module !== module) {
                unknown();
                stopPolling();
                return;
            }
            if (state && state.module === module && (state.status === "BUSY" ||
                    (state.status === "AVAILABLE" && !("protocol" in state)))) {
                var busy = state.status === "BUSY";
                var protocol = ["DCS", "DExtra", "DPlus"].indexOf(state.protocol) >= 0;
                indicator.textContent = "PARROT " + state.status + (busy && protocol ? " (" + state.protocol + ")" : "");
                indicator.style.color = busy ? "red" : "green";
                snapshot();
                resetRetry();
                next = Date.now() + delay;
            } else {
                unknown();
                next = Date.now() + (retry || delay);
                retry = Math.max(delay, Math.min(30000, 2 * (retry || delay)));
                try {
                    sessionStorage.setItem(key, JSON.stringify({module: module, delay: delay, next: next, retry: retry}));
                } catch (ignore) {}
            }
            schedulePoll();
        };
        xhr.open("GET", "./index.php?parrot=1", true);
        xhr.timeout = 5000;
        xhr.send();
    }

    function stopPolling() {
        resetRetry();
        delay = 0;
    }

    function bindStatus() {
        cancelPoll();
        clearTimeout(expiry);
        expires = 0;
        indicator = document.getElementById("parrot-status");
        var letter = indicator && indicator.getAttribute("data-module");
        var policy = indicator ? <?php echo $parrotDelay; ?> : 0;
        if (letter !== module || policy !== delay) {
            resetRetry();
            module = letter;
            delay = policy;
            restoreRetry();
        }
        if (!indicator) return;
        snapshot();
        // A successful HTML response says nothing about endpoint recovery.
        next = Math.max(retry ? next : 0, Date.now() + delay);
        schedulePoll();
    }

    document.addEventListener("visibilitychange", function () {
        if (document.hidden) cancelPoll();
        else {
            armExpiry();
            schedulePoll();
        }
    });
<?php } else { ?>
    function cancelPoll() {}
    function schedulePoll() {}
    function bindStatus() {
<?php if ($statusView) { ?>
        clearTimeout(expiry);
        indicator = document.getElementById("parrot-status");
        if (indicator) snapshot();
<?php } ?>
    }
<?php } ?>
    function schedulePage() {
        clearTimeout(pageTimer);
        if (pageDelay && !editing && !loading && !away) {
            pageTimer = setTimeout(reload, pageDelay);
        }
    }

    function cancelPage() {
        clearTimeout(pageTimer);
        loading = null;
    }

    function bindFilters() {
        // Replace the legacy inline blur timers on repeaters and journal pages too.
        var fields = document.querySelectorAll("input.FilterField, input[name=txtPeerCallsignFilter], select[name=dashboard_node_visibility]");
        editing = false;
        for (var i = 0; i < fields.length; i++) {
            fields[i].onfocus = pageDelay ? focusFilter : null;
            fields[i].onblur = pageDelay ? blurFilter : null;
            if (fields[i] === document.activeElement) editing = true;
        }
    }

    function focusFilter() {
        editing = true;
        cancelPage();
        schedulePoll();
    }

    function blurFilter() {
        editing = false;
        schedulePage();
    }

    function reload() {
        if (loading || away || editing || !pageDelay) return;
        cancelPoll();
        // A cancelled or stalled navigation may leave this document active.
        var current = loading = {};
        pageTimer = setTimeout(function () {
            if (loading !== current) return;
            loading = null;
            unknown();
            schedulePage();
            schedulePoll();
        }, 15000);
<?php if ($_SERVER['REQUEST_METHOD'] === 'POST' || isset($_GET['do'])) { ?>
        document.location.href = <?php echo json_encode('./index.php' . ($_GET['show'] !== '' ? '?show=' . $_GET['show'] : '')); ?>;
<?php } else { ?>
        document.location.reload();
<?php } ?>
    }

    document.addEventListener("DOMContentLoaded", function () {
        bindFilters();
        schedulePage();
        bindStatus();
    });
    window.addEventListener("pagehide", function () {
        away = true;
        cancelPage();
        cancelPoll();
    });
    window.addEventListener("pageshow", function (event) {
        if (!event.persisted) return;
        cancelPage();
        cancelPoll();
        away = false;
        bindFilters();
        schedulePage();
        armExpiry();
        schedulePoll();
    });
})();
</script>
<?php
function DashboardCallsignHidden($callsign) {
    global $PageOptions;
    if (empty($PageOptions['HiddenCallsigns']) || !is_array($PageOptions['HiddenCallsigns'])) return false;
    $callsign = explode(' ', trim($callsign), 2)[0];
    foreach ($PageOptions['HiddenCallsigns'] as $pattern) {
        if (!is_string($pattern)) continue;
        $pattern = trim($pattern);
        if ($pattern === '') continue;
        if (substr($pattern, -1) === '*') {
            if ($pattern === '*' || stripos($callsign, substr($pattern, 0, -1)) === 0) return true;
        } elseif (strcasecmp($callsign, $pattern) === 0) {
            return true;
        }
    }
    return false;
}

// Keep the original node indices and module order without changing reflector data.
$VisibleNodes = array();
$ModuleUsers = array();
foreach ($Reflector->Nodes as $nodeIndex => $node) {
    if (DashboardCallsignHidden($node->GetCallsign())) continue;
    $VisibleNodes[] = $nodeIndex;
    $module = $node->GetLinkedModule();
    if ($module !== '') $ModuleUsers[$module][] = $node->GetRandomID();
}
// All Nodes changes the Repeaters / Nodes presentation only, never module membership or Last Heard.
$NodeListIndices = $NodeViewAll ? array_keys($Reflector->Nodes) : $VisibleNodes;

// PHP's date.timezone may be UTC even when the host uses a different zone.
// Resolve once per page. Never change the timezone used by legacy XML parsing.
function LastHeardServerZone() {
    $link = @readlink('/etc/localtime');
    if ($link && preg_match('~(?:^|/)zoneinfo/(?:posix/|right/)?(.+)$~D', $link, $match)) {
        $name = $match[1];
    } else {
        // For copied zone files, reject stale timezone names.
        $name = trim((string)@file_get_contents('/etc/timezone', false, null, 0, 128));
        if ($name === '') $name = ltrim((string)getenv('TZ', true), ':');
        if (!preg_match('~^[A-Za-z0-9_+/-]+$~D', $name)) return null;
        $rules = @file_get_contents('/etc/localtime');
        if ($rules !== false && $rules !== @file_get_contents('/usr/share/zoneinfo/'.$name)) return null;
    }
    try {
        $zone = new DateTimeZone($name);
        return $zone->getLocation() !== false ? $zone : null;
    } catch (Exception $e) {
        return null;
    }
}

// Keep the epoch for sorting and browser display. Never parse formatted dates.
function LastHeardCell($stamp, $now) {
    if (!is_int($stamp) || $stamp < 0 || $stamp > $now) return '<td>—</td>';
    global $eventServerZone, $eventDefault;
    $server = $eventServerZone
        ? (new DateTimeImmutable('@'.$stamp))->setTimezone($eventServerZone)->format('d.m.Y H:i')
        : null;
    $text = $eventDefault === 'SERVER' && $server ? $server : gmdate('d.m.Y H:i', $stamp);
    return '<td data-event-time="'.$stamp.'" data-order="'.$stamp.'"'.
        ($server ? ' data-server-time="'.$server.'"' : '').'>'.$text.'</td>';
}
?>
<script>
function displayEventTimes() {
    var box = document.getElementById('event-zone');
    if (!box) return;
    var menu = box.querySelector('select');
    var key = 'xlx.time.' + location.pathname.replace(/index[.]php$/, '');
    var mode = box.getAttribute('data-default');
    if (menu) {
        try {
            var saved = localStorage.getItem(key);
            if (saved === 'UTC' || saved === 'SERVER' || saved === 'LOCAL') mode = saved;
        } catch (ignore) {}
        menu.value = mode;
        menu.hidden = false;
        menu.onchange = function () {
            try { localStorage.setItem(key, menu.value); } catch (ignore) {}
            render(menu.value);
        };
    }

    function pad(n) { return n < 10 ? '0' + n : String(n); }
    function render(choice) {
        var local = choice === 'LOCAL';
        var zone = 'UTC';
        if (choice === 'SERVER') {
            var name = box.getAttribute('data-server-zone');
            zone = name ? (menu ? name : 'Server Time (' + name + ')') : 'Server time unavailable (UTC)';
        } else if (local) {
            zone = 'Local Time';
            try { zone = Intl.DateTimeFormat().resolvedOptions().timeZone || zone; } catch (ignore) {}
        }
        box.querySelector('span').textContent = menu && choice === 'UTC' ? '' : zone;
        var cells = document.querySelectorAll('td[data-event-time]');
        for (var i = 0; i < cells.length; i++) {
            var cell = cells[i];
            if (choice === 'SERVER' && cell.hasAttribute('data-server-time')) {
                cell.textContent = cell.getAttribute('data-server-time');
                continue;
            }
            var d = new Date(Number(cell.getAttribute('data-event-time')) * 1000);
            cell.textContent = local
                ? pad(d.getDate()) + '.' + pad(d.getMonth()+1) + '.' + d.getFullYear() + ' ' + pad(d.getHours()) + ':' + pad(d.getMinutes())
                : pad(d.getUTCDate()) + '.' + pad(d.getUTCMonth()+1) + '.' + d.getUTCFullYear() + ' ' + pad(d.getUTCHours()) + ':' + pad(d.getUTCMinutes());
        }
    }
    render(mode);
}
document.addEventListener('DOMContentLoaded', displayEventTimes);
</script>
</head>
<body>
<?php if (file_exists("./tracking.php")) {
    include_once("tracking.php");
} ?>
<nav class="navbar navbar-inverse navbar-fixed-top">
    <div class="container-fluid">
        <div class="navbar-header">
            <button type="button" class="navbar-toggle collapsed" data-toggle="collapse" data-target="#navbar"
                    aria-expanded="false" aria-controls="navbar">
                <span class="sr-only">Toggle navigation</span>
                <span class="icon-bar"></span>
                <span class="icon-bar"></span>
                <span class="icon-bar"></span>
            </button>
            <span class="navbar-brand"><?php echo $Reflector->GetReflectorName(); ?> Multiprotocol Gateway</span>
        </div>
        <div id="navbar" class="navbar-collapse collapse">
            <ul class="nav navbar-nav navbar-right">
                <li class="navbar-info"><?php echo $Reflector->GetVersion(); ?> - Dashboard
                    v<?php echo $PageOptions['DashboardVersion']; ?></li>
                <li class="navbar-info">Service
                    uptime: <?php echo FormatSeconds($Reflector->GetServiceUptime()); ?></li>
            </ul>
        </div>
    </div>
</nav>

<div class="container-fluid">
    <div class="row">
        <div class="col-sm-3 col-md-2 sidebar">
            <ul class="nav nav-sidebar">
                <li<?php echo (($_GET['show'] == "users") || ($_GET['show'] == "")) ? ' class="active"' : ''; ?>><a
                            href="./index.php">Users / Modules</a></li>
                <li<?php echo ($_GET['show'] == "repeaters") ? ' class="active"' : ''; ?>><a
                            href="./index.php?show=repeaters">Repeaters / Nodes (<?php echo count($NodeListIndices); ?>
                        )</a></li>
                <li<?php echo ($_GET['show'] == "peers") ? ' class="active"' : ''; ?>><a href="./index.php?show=peers">Peers
                        (<?php echo $Reflector->PeerCount(); ?>)</a></li>
                <?php if (!empty($PageOptions['YSFPeerPage']['Show'])): ?>
                <li<?php echo ($_GET['show'] == "ysfpeers") ? ' class="active"' : ''; ?>><a href="./index.php?show=ysfpeers"><?php echo SafeOutput($PageOptions['YSFPeerPage']['PageTitle']); ?>
                        (<?php echo intval(count($YSFPeers)); ?>)</a></li>
                <?php endif; ?>
                <?php if (!empty($PageOptions['NXDNPeerPage']['Show'])): ?>
                <li<?php echo ($_GET['show'] == "nxdnpeers") ? ' class="active"' : ''; ?>><a href="./index.php?show=nxdnpeers"><?php echo SafeOutput($PageOptions['NXDNPeerPage']['PageTitle']); ?>
                        (<?php echo intval(count($NXDNPeers)); ?>)</a></li>
                <?php endif; ?>
                <?php if (!empty($PageOptions['P25PeerPage']['Show'])): ?>
                <li<?php echo ($_GET['show'] == "p25peers") ? ' class="active"' : ''; ?>><a href="./index.php?show=p25peers"><?php echo SafeOutput($PageOptions['P25PeerPage']['PageTitle']); ?>
                        (<?php echo intval(count($P25Peers)); ?>)</a></li>
                <?php endif; ?>
                <li<?php echo ($_GET['show'] == "reflectors") ? ' class="active"' : ''; ?>><a
                            href="./index.php?show=reflectors">Reflectorlist</a></li>
                <li<?php echo ($_GET['show'] == "liveircddb") ? ' class="active"' : ''; ?>><a
                            href="./index.php?show=liveircddb">D-Star live</a></li>
            </ul>
        </div>
        <div class="col-sm-9 col-sm-offset-3 col-md-10 col-md-offset-2 main">
<?php if (in_array($_GET['show'] ?? '', ['', 'users', 'repeaters', 'peers'], true)) {
$eventDefault = $PageOptions['DefaultTimeDisplay'] ?? 'UTC';
if (!in_array($eventDefault, ['UTC', 'SERVER', 'LOCAL'], true)) $eventDefault = 'UTC';
$eventToggle = $PageOptions['TimeDisplayToggle'] ?? true;
$eventServerZone = ($eventToggle || $eventDefault === 'SERVER') ? LastHeardServerZone() : null;
$eventZoneName = $eventServerZone ? htmlspecialchars($eventServerZone->getName(), ENT_QUOTES, 'UTF-8') : '';
?>
<div id="event-zone" class="text-right small" style="margin-bottom:5px" data-default="<?php echo $eventDefault; ?>" data-server-zone="<?php echo $eventZoneName; ?>">
    Last heard: <span><?php echo $eventDefault === 'SERVER' && $eventZoneName ? 'Server Time ('.$eventZoneName.')' : 'UTC'; ?></span>
    <?php if ($eventToggle) { ?>
    <select hidden class="form-control input-sm" style="display:inline-block;width:auto" aria-label="Last heard time zone">
        <option value="UTC">UTC</option>
        <option value="SERVER">Server Time</option>
        <option value="LOCAL">Local Time</option>
    </select>
    <?php } ?>
</div>
<?php } ?>
<?php if ($NodeVisibilityEnabled && $NodeVisibilityPage) { ?>
<form method="post" action="./index.php?show=repeaters" class="text-right small" style="margin-bottom:5px">
    <label>Nodes: <select name="dashboard_node_visibility" class="form-control input-sm" style="display:inline-block;width:auto" onchange="this.form.submit()">
        <option value="filtered"<?php if (!$NodeViewAll) echo ' selected'; ?>>Filtered</option>
        <option value="all"<?php if ($NodeViewAll) echo ' selected'; ?>>All Nodes</option>
    </select></label>
    <noscript><button type="submit">Apply</button></noscript>
</form>
<?php } ?>

            <?php
            if ($CallingHome['Active']) {
                if (!is_readable($CallingHome['HashFile']) && (!is_writeable($CallingHome['HashFile']))) {
                    echo '
         <div class="error">
            your private hash in ' . $CallingHome['HashFile'] . ' could not be created, please check your config file and the permissions for the defined folder.
         </div>';
                }
            }

            // Validate 'do' parameter — only resetfilter is accepted via GET
            if (isset($_GET['do']) && $_GET['do'] !== 'resetfilter') {
                unset($_GET['do']);
            }

            switch ($_GET['show']) {
                case 'users'      :
                    require_once("./pgs/users.php");
                    break;
                case 'repeaters'  :
                    require_once("./pgs/repeaters.php");
                    break;
                case 'liveircddb' :
                    require_once("./pgs/liveircddb.php");
                    break;
                case 'peers'      :
                    require_once("./pgs/peers.php");
                    break;
                case 'reflectors' :
                    require_once("./pgs/reflectors.php");
                    break;
                case 'ysfpeers'   :
                    require_once("./pgs/ysfpeers.php");
                    break;
                case 'nxdnpeers'  :
                    require_once("./pgs/nxdnpeers.php");
                    break;
                case 'p25peers'   :
                    require_once("./pgs/p25peers.php");
                    break;
                default           :
                    require_once("./pgs/users.php");
            }

            ?>

        </div>
    </div>
</div>

<footer class="footer">
    <div class="container">
        <p><a href="mailto:<?php echo SafeOutputAttr($PageOptions['ContactEmail']); ?>"><?php echo SafeOutput($PageOptions['ContactEmail']); ?></a>
        </p>
    </div>
</footer>

<!-- Bootstrap core JavaScript
 ================================================== -->
<!-- Placed at the end of the document so the pages load faster -->
<script src="https://ajax.googleapis.com/ajax/libs/jquery/1.11.3/jquery.min.js"></script>
<script>window.jQuery || document.write('<script src="../../assets/js/vendor/jquery.min.js"><\/script>')</script>
<script src="js/bootstrap.min.js"></script>
<!-- IE10 viewport hack for Surface/desktop Windows 8 bug -->
<script src="js/ie10-viewport-bug-workaround.js"></script>
</body>
</html>
