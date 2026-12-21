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

// Secure session configuration
ini_set('session.cookie_httponly', 1);
ini_set('session.cookie_samesite', 'Strict');
if (isset($_SERVER['HTTPS']) && $_SERVER['HTTPS'] === 'on') {
    ini_set('session.cookie_secure', 1);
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

if (file_exists("./pgs/functions.php"))   { require_once("./pgs/functions.php"); } else { die("functions.php does not exist."); }
if (file_exists("./pgs/config.inc.php"))  { require_once("./pgs/config.inc.php"); } else { die("config.inc.php does not exist."); }

if (!class_exists('ParseXML'))   require_once("./pgs/class.parsexml.php");
if (!class_exists('Node'))       require_once("./pgs/class.node.php");
if (!class_exists('xReflector')) require_once("./pgs/class.reflector.php");
if (!class_exists('Station'))    require_once("./pgs/class.station.php");
if (!class_exists('Peer'))       require_once("./pgs/class.peer.php");
if (!class_exists('Interlink'))  require_once("./pgs/class.interlink.php");

// Validate 'show' parameter
$allowed_pages = ['users', 'repeaters', 'liveircddb', 'peers', 'modules', 'reflectors', 'traffic', 'ysfpeers', 'nxdnpeers', 'p25peers'];
if (!isset($_GET['show'])) {
    $_GET['show'] = '';
} elseif (!in_array($_GET['show'], $allowed_pages, true)) {
    $_GET['show'] = '';
}

// Validate 'do' parameter for filter resets
if (isset($_GET['do']) && $_GET['do'] !== 'resetfilter') {
    unset($_GET['do']);
}

// Validate 'callhome' parameter
if (isset($_GET['callhome'])) {
    $_GET['callhome'] = filter_var($_GET['callhome'], FILTER_VALIDATE_BOOLEAN, FILTER_NULL_ON_FAILURE);
    if ($_GET['callhome'] === null) {
        unset($_GET['callhome']);
    }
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

// Pre-parse peer reflector data so nav menu can show live counts.
// Results are reused by the page files (they check isset() before re-parsing).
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
   $LastSync = 0;
   $Hash = "";
   
   if (!file_exists($CallingHome['HashFile'])) {
      $Ressource = fopen($CallingHome['HashFile'], "w+"); 
      if ($Ressource) { 
         $Hash = CreateCode(16);
		   @fwrite($Ressource, "<?php\n"); 
		   @fwrite($Ressource, "\n".'$Hash = "'.$Hash.'";'); 
		   @fwrite($Ressource, "\n\n".'?>'); 
		   @fflush($Ressource); 
		   @fclose($Ressource); 
		   @chmod($HashFile, 0777); 
		}
   }
   else {
      require_once($CallingHome['HashFile']);
   }
   
   if (@file_exists($CallingHome['LastCallHomefile'])) {
      if (@is_readable($CallingHome['LastCallHomefile'])) {
         $tmp      = @file($CallingHome['LastCallHomefile']);
         if (isset($tmp[0])) {
            $LastSync = $tmp[0];
         }
         unset($tmp);
      }
   }
         
   if ($LastSync < (time() - $CallingHome['PushDelay'])) { 
      $CallHomeNow = true;
      $Ressource = @fopen($CallingHome['LastCallHomefile'], "w+"); 
	   if ($Ressource) { 
	      @fwrite($Ressource, time()); 
		   @fflush($Ressource); 
		   @fclose($Ressource); 
		   @chmod($HashFile, 0777); 
		}
   }  
   
   if ($CallHomeNow || isset($_GET['callhome'])) {
      $Reflector->SetCallingHome($CallingHome, $Hash);
      $Reflector->ReadInterlinkFile();
      $Reflector->PrepareInterlinkXML();
      $Reflector->PrepareReflectorXML();
      $Reflector->CallHome();
   }
   
}
else {
   $Hash = "";
}


?><!DOCTYPE html PUBLIC "-//W3C//DTD XHTML 1.0 Strict//EN"
"http://www.w3.org/TR/xhtml1/DTD/xhtml1-strict.dtd">
<html xmlns="http://www.w3.org/1999/xhtml">
<head>
   <meta http-equiv="content-type" content="text/html; charset=utf-8" />
   <meta name="description" content="<?php echo sanitize_attribute($PageOptions['MetaDescription']); ?>" />
   <meta name="keywords"    content="<?php echo sanitize_attribute($PageOptions['MetaKeywords']); ?>" />
   <meta name="author"      content="<?php echo sanitize_attribute($PageOptions['MetaAuthor']); ?>" />
   <meta name="revisit"     content="<?php echo sanitize_attribute($PageOptions['MetaRevisit']); ?>" />
   <meta name="robots"      content="<?php echo sanitize_attribute($PageOptions['MetaRobots']); ?>" />
   
   <meta http-equiv="content-type" content="text/html; charset=utf-8" />
   <title><?php echo sanitize_output($Reflector->GetReflectorName()); ?> Reflector Dashboard</title>
   <link rel="stylesheet" type="text/css" href="./css/layout.css">
   <link rel="icon" href="./favicon.ico" type="image/vnd.microsoft.icon"><?php

   $parrotDelay = ParrotRefreshDelay($PageOptions);
   $pageDelay = $PageOptions['PageRefreshActive'] && !in_array($_GET['show'], array('liveircddb', 'reflectors', 'interlinks'), true)
      ? (int)$PageOptions['PageRefreshDelay'] : 0;
   // The existing AJAX refresh replaces only the body. Keep one controller
   // in the original head and send the current polling policy in each body.
   if (empty($_SERVER['HTTP_X_REQUESTED_WITH']) || $_SERVER['HTTP_X_REQUESTED_WITH'] !== 'XMLHttpRequest') {
      // Build refresh URL preserving show and page parameters
      $refreshParams = array();
      if (!empty($_GET['show'])) {
         $refreshParams[] = 'show=' . urlencode($_GET['show']);
      }
      if (!empty($_GET['page']) && intval($_GET['page']) > 1) {
         $refreshParams[] = 'page=' . intval($_GET['page']);
      }
      $refreshUrl = './index.php' . (!empty($refreshParams) ? '?' . implode('&', $refreshParams) : '');

      $statusView = in_array($_GET['show'], array('', 'users', 'modules'), true);
?>
<?php if ($pageDelay) { ?>
   <script src="./js/jquery-1.12.4.min.js"></script>
<?php } ?>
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
<?php if ($statusView && ($pageDelay || $parrotDelay)) { ?>
    var timer, request, delay = 0, module, next = 0, retry = 0;
    function resetRetry() { retry = 0; }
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
        var policy = indicator ? Number(document.getElementById("top").getAttribute("data-parrot-delay")) : 0;
        if (letter !== module || policy !== delay) {
            resetRetry();
            module = letter;
            delay = policy;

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
        var old = loading;
        loading = null;
        if (old) old.abort();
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
        var current = loading = $.ajax({
            url: <?php echo json_encode($refreshUrl); ?>,
            dataType: "html",
            timeout: 15000
        });
        var replaced = false;
        current.done(function (data) {
            if (typeof data !== "string") return;
            if (loading !== current) return;
            var start = data.indexOf("<bo" + "dy"), end = data.indexOf("</bo" + "dy>");
            if (start >= 0 && end > start) {
                $("body").html(data.substring(data.indexOf(">", start) + 1, end));
                displayEventTimes();
                replaced = true;
            }
        }).always(function () {
            if (loading !== current) return;
            loading = null;
            if (replaced) bindFilters();
            schedulePage();
            if (replaced) bindStatus();
            else {
                unknown();
                schedulePoll();
            }
        });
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
<?php } ?>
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
function LastHeardCell($stamp, $now, $userColumn = false) {
    $td = $userColumn ? '<td width="150"' : '<td';
    if (!is_int($stamp) || $stamp < 0 || $stamp > $now) return $td.'>—</td>';
    global $eventServerZone, $eventDefault;
    $server = $eventServerZone
        ? (new DateTimeImmutable('@'.$stamp))->setTimezone($eventServerZone)->format('d.m.Y H:i')
        : null;
    $text = $eventDefault === 'SERVER' && $server ? $server : gmdate('d.m.Y H:i', $stamp);
    return $td.' data-event-time="'.$stamp.'" data-order="'.$stamp.'"'.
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
   <?php if (file_exists("./tracking.php")) { include_once("tracking.php"); }?>
   <div id="top" data-parrot-delay="<?php echo $parrotDelay; ?>"><img src="./img/header.jpg" alt="XLX Multiprotocol Gateway Reflector" style="margin-top:15px;" />
      <br />&nbsp;&nbsp;&nbsp;<?php echo sanitize_output($Reflector->GetReflectorName()); ?>&nbsp;v<?php echo sanitize_output($Reflector->GetVersion()); ?>&nbsp;-&nbsp;Dashboard v<?php echo sanitize_output($PageOptions['DashboardVersion']); ?>&nbsp;<?php echo sanitize_output($PageOptions['CustomTXT']); ?>&nbsp;&nbsp;/&nbsp;&nbsp;Service uptime: <span id="suptime"><?php echo FormatSeconds($Reflector->GetServiceUptime()); ?></span></div>
   <div id="menubar">
      <div id="menu">
         <table border="0">
            <tr>
               <td><a href="./index.php" class="menulink<?php if ($_GET['show'] == '') { echo 'active'; } ?>">Users / Modules</a></td>
<td><a href="./index.php?show=repeaters" class="menulink<?php if ($_GET['show'] == 'repeaters') { echo 'active'; } ?>">Repeaters / Nodes (<?php echo count($NodeListIndices); ?>)</a></td>
<td><a href="./index.php?show=peers" class="menulink<?php if ($_GET['show'] == 'peers') { echo 'active'; } ?>">Peers (<?php echo intval($Reflector->PeerCount()); ?>)</a></td>
               <?php

               if (!empty($PageOptions['YSFPeerPage']['Show'])) {
                   echo '
               <td><a href="./index.php?show=ysfpeers" class="menulink';
                   if ($_GET['show'] == 'ysfpeers') { echo 'active'; }
                   echo '">' . sanitize_output($PageOptions['YSFPeerPage']['PageTitle'])
                       . ' (' . intval(count($YSFPeers)) . ')</a></td>';
               }

               if (!empty($PageOptions['NXDNPeerPage']['Show'])) {
                   echo '
               <td><a href="./index.php?show=nxdnpeers" class="menulink';
                   if ($_GET['show'] == 'nxdnpeers') { echo 'active'; }
                   echo '">' . sanitize_output($PageOptions['NXDNPeerPage']['PageTitle'])
                       . ' (' . intval(count($NXDNPeers)) . ')</a></td>';
               }

               if (!empty($PageOptions['P25PeerPage']['Show'])) {
                   echo '
               <td><a href="./index.php?show=p25peers" class="menulink';
                   if ($_GET['show'] == 'p25peers') { echo 'active'; }
                   echo '">' . sanitize_output($PageOptions['P25PeerPage']['PageTitle'])
                       . ' (' . intval(count($P25Peers)) . ')</a></td>';
               }

               ?>
               <td><a href="./index.php?show=modules" class="menulink<?php if ($_GET['show'] == 'modules') { echo 'active'; } ?>">Modules list</a></td>
               <td><a href="./index.php?show=reflectors" class="menulink<?php if ($_GET['show'] == 'reflectors') { echo 'active'; } ?>">Reflectors list</a></td>
               <?php

               if ($PageOptions['Traffic']['Show']) {
                   echo '
               <td><a href="./index.php?show=traffic" class="menulink';
                   if ($_GET['show'] == 'traffic') { echo 'active'; }
                   echo '">Traffic statistics</a></td>';
               }
		     if ($PageOptions['IRCDDB']['Show']) {
                   echo '
               <td><a href="./index.php?show=liveircddb" class="menulink';
                   if ($_GET['show'] == 'liveircddb') { echo 'active'; }
                   echo '">D-Star live</a></td>';
              }

               ?>
            </tr>
          </table>
      </div>
   </div>
   <div id="content" align="center">
<?php if (in_array($_GET['show'] ?? '', ['', 'users', 'repeaters', 'peers'], true)) {
$eventDefault = $PageOptions['DefaultTimeDisplay'] ?? 'UTC';
if (!in_array($eventDefault, ['UTC', 'SERVER', 'LOCAL'], true)) $eventDefault = 'UTC';
$eventToggle = $PageOptions['TimeDisplayToggle'] ?? true;
$eventServerZone = ($eventToggle || $eventDefault === 'SERVER') ? LastHeardServerZone() : null;
$eventZoneName = $eventServerZone ? htmlspecialchars($eventServerZone->getName(), ENT_QUOTES, 'UTF-8') : '';
?>
<div id="event-zone" style="font-size:16px;margin-bottom:5px" data-default="<?php echo $eventDefault; ?>" data-server-zone="<?php echo $eventZoneName; ?>">
    Last heard: <span><?php echo $eventDefault === 'SERVER' && $eventZoneName ? 'Server Time ('.$eventZoneName.')' : 'UTC'; ?></span>
    <?php if ($eventToggle) { ?>
    <select hidden style="font:inherit;font-size:14px" aria-label="Last heard time zone">
        <option value="UTC">UTC</option>
        <option value="SERVER">Server Time</option>
        <option value="LOCAL">Local Time</option>
    </select>
    <?php } ?>
</div>
<?php } ?>
<?php if ($NodeVisibilityEnabled && $NodeVisibilityPage) { ?>
<form method="post" action="./index.php?show=repeaters" style="font-size:16px;margin-bottom:5px">
    <label>Nodes: <select name="dashboard_node_visibility" style="font:inherit;font-size:14px" onchange="this.form.submit()">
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
            your private hash in '.sanitize_output($CallingHome['HashFile']).' could not be created, please check your config file and the permissions for the defined folder.
         </div>';
      }
   }

   switch ($_GET['show']) {
      case 'users'      : require_once("./pgs/users.php"); break;
      case 'repeaters'  : require_once("./pgs/repeaters.php"); break;
      case 'liveircddb' : require_once("./pgs/liveircddb.php"); break;
      case 'peers'      : require_once("./pgs/peers.php"); break;
      case 'modules'    : require_once("./pgs/modules.php"); break;
      case 'reflectors' : require_once("./pgs/reflectors.php"); break;
      case 'traffic'		: require_once("./pgs/traffic.php"); break;
      case 'ysfpeers'   : require_once("./pgs/ysfpeers.php"); break;
      case 'nxdnpeers'  : require_once("./pgs/nxdnpeers.php"); break;
      case 'p25peers'   : require_once("./pgs/p25peers.php"); break;
      default           : require_once("./pgs/users.php");
   }

?>

   <div style="width:100%;text-align:center;margin-top:50px;"><a href="mailto:<?php echo sanitize_attribute($PageOptions['ContactEmail']); ?>" style="font-family:verdana;color:#000000;font-size:12pt;text-decoration:none;"><?php echo sanitize_output($PageOptions['ContactEmail']); ?></a></div>

   </div>

</body>
</html>
